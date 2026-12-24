/*
 * GPU work for q63ram: runs in a process of its own, checks its own results.
 * Taken from gpulab.c (the GPU speed test).
 */
#include <EGL/egl.h>
#include <GLES3/gl31.h>
#include <stdatomic.h>
#include <sys/prctl.h>
#include <sys/wait.h>

enum { MATH, INTS, MEMORY, SCENE, MIX, KINDS };
#define GRID   256
#define WORDS  (GRID * GRID)
#define MEMW   (2 << 20)                 // 8 MB
#define SIDE   1024
static struct shared {
	atomic_int up, quit, bursts;
	_Atomic double beat;
	int loops[KINDS];
	atomic_long runs[KINDS], bad[KINDS];
	char why[200], gpu[100];
	uint32_t math[WORDS], ints[WORDS], mem[MEMW], img[SIDE * SIDE];
} *sh;
#define HEAD "#version 310 es\nprecision highp float; precision highp int;\n"
static const char *S_MATH = HEAD
"layout(local_size_x=8,local_size_y=8) in; layout(std430,binding=0) writeonly buffer O{uint o[];}; uniform int loops;\n"
"void main(){ uint id=gl_GlobalInvocationID.y*256u+gl_GlobalInvocationID.x;\n"
" vec4 a=vec4(id&255u,(id>>4)&255u,(id>>8)&255u,(id*37u)&255u)*0.0035+vec4(0.05,0.051,0.052,0.053);\n"
" vec4 b=a.yzwx*0.97+0.011, c=a.zwxy*0.95+0.017, d=a.wxyz*0.93+0.023;\n"
" uvec4 h=uvec4(id,id^0x9e3779b9u,~id,id*7u);\n"
" for(int i=0;i<loops;i++){\n"
"  a=a*(3.91-3.91*a); h+=floatBitsToUint(a); b=b*(3.87-3.87*b); h^=floatBitsToUint(b);\n"
"  c=c*(3.95-3.95*c); h+=floatBitsToUint(c); d=d*(3.99-3.99*d); h^=floatBitsToUint(d);\n"
"  a+=(b-a)*0.013; b+=(c-b)*0.017; c+=(d-c)*0.011; d+=(a-d)*0.007;\n"
"  a=a*(3.93-3.93*a); h+=floatBitsToUint(a); b=b*(3.89-3.89*b); h^=floatBitsToUint(b);\n"
"  c=c*(3.97-3.97*c); h+=floatBitsToUint(c); d=d*(3.86-3.86*d); h^=floatBitsToUint(d);\n"
"  h=h.yzwx+(h<<5); }\n"
" o[id]=h.x^h.y^h.z^h.w; }";
static const char *S_INTS = HEAD
"layout(local_size_x=8,local_size_y=8) in; layout(std430,binding=0) writeonly buffer O{uint o[];}; uniform int loops;\n"
"void main(){ uint id=gl_GlobalInvocationID.y*256u+gl_GlobalInvocationID.x;\n"
" uvec4 x=uvec4(id)*uvec4(0x9e3779b1u,0x85ebca77u,0xc2b2ae3du,0x27d4eb2fu)+uvec4(1u,2u,3u,4u);\n"
" for(int i=0;i<loops;i++){ x=x*0x2545f491u+x.yzwx; x^=x>>15; x=((x<<7)|(x>>25))+uint(i); x=x*0x5bd1e995u^x.zwxy; }\n"
" o[id]=x.x^x.y^x.z^x.w; }";
static const char *S_MEM = HEAD
"layout(local_size_x=128) in; layout(std430,binding=0) readonly buffer A{uint a[];}; layout(std430,binding=1) writeonly buffer B{uint b[];};\n"
"uniform uint k;\n"
"void main(){ uint i=gl_GlobalInvocationID.x; uint v=a[(i*0x9e3779b1u+k)&2097151u]; b[i]=v*0x85ebca77u+(v>>13)+i; }";
static const char *S_VERT = HEAD
"uniform int full; uniform float zoff; out vec3 n; out vec2 uv; out vec3 p; flat out int who;\n"
"void main(){ who=gl_InstanceID;\n"
" if(full==1){ vec2 q=vec2(gl_VertexID==1?3.0:-1.0,gl_VertexID==2?3.0:-1.0); gl_Position=vec4(q,0.999,1.0); uv=q*0.7; n=vec3(q*0.2,1.0); p=vec3(q,-3.0); return; }\n"
" int q=gl_VertexID/6,c=gl_VertexID%6; vec2 g=vec2(q%96,q/96)+vec2((c==1||c==2||c==4)?1:0,(c==2||c==4||c==5)?1:0);\n"
" float a=g.x*6.2831853/96.0,b=g.y*6.2831853/32.0,s=float(gl_InstanceID),r=0.15+0.035*sin(a*5.0+s);\n"
" vec3 v=vec3((0.42+r*cos(b))*cos(a),(0.42+r*cos(b))*sin(a),r*sin(b)), m=vec3(cos(b)*cos(a),cos(b)*sin(a),sin(b));\n"
" float x=s*0.7+0.3,y=s*1.3; mat3 R=mat3(cos(x),sin(x),0,-sin(x),cos(x),0,0,0,1)*mat3(1,0,0,0,cos(y),sin(y),0,-sin(y),cos(y));\n"
" p=R*v+vec3(mod(s,6.0)*0.42-1.05,floor(s/6.0)*0.52-0.8,-2.6-0.13*mod(s*2.3,3.0)+zoff); n=R*m; uv=g*vec2(0.05,0.12)+s;\n"
" gl_Position=vec4(p.x*1.7,p.y*1.7,-p.z*1.02-0.2,-p.z); }";
static const char *S_FRAG = HEAD
"precision highp sampler2D; uniform sampler2D tex; uniform int loops; uniform float alpha; in vec3 n; in vec2 uv; in vec3 p; flat in int who; layout(location=0) out vec4 o;\n"
"void main(){ vec3 N=normalize(n); vec2 w=uv*3.0; vec4 s=vec4(0.0); float amp=0.5;\n"
" for(int i=0;i<loops;i++){ vec4 t=texture(tex,w+s.xy*0.07); s+=t*amp; w=mat2(1.6,1.2,-1.2,1.6)*w+t.zw*0.11; amp*=0.72; }\n"
" vec3 L=normalize(vec3(0.4,0.7,0.8)); float d=max(dot(N,L),0.0),h=pow(max(dot(reflect(-L,N),normalize(-p)),0.001),24.0);\n"
" o=vec4(fract(s.xyz*(1.35+d)+h*0.6+exp2(-length(p))*0.2+float(who)*0.03),1.0)*alpha; }";

static GLuint prog[KINDS], out[2], mbuf[3], pbo, fbo[2], rb[3], tex, vao;
static uint32_t *seedmem;

static void die(const char *f, ...)
{
	va_list a; va_start(a, f); vsnprintf(sh->why, sizeof sh->why, f, a); va_end(a);
	atomic_store(&sh->up, -1);
	_exit(3);
}

static GLuint compile(GLenum type, const char *src)
{
	GLuint s = glCreateShader(type); GLint ok; char log[180];
	glShaderSource(s, 1, &src, NULL); glCompileShader(s); glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
	if (!ok) { glGetShaderInfoLog(s, sizeof log, NULL, log); die("shader: %s", log); }
	return s;
}

static GLuint link_(GLuint a, GLuint b)
{
	GLuint p = glCreateProgram(); GLint ok; char log[180];
	glAttachShader(p, a); if (b) glAttachShader(p, b);
	glLinkProgram(p); glGetProgramiv(p, GL_LINK_STATUS, &ok);
	if (!ok) { glGetProgramInfoLog(p, sizeof log, NULL, log); die("program: %s", log); }
	return p;
}

static GLuint buffer(GLenum t, size_t n, const void *d, GLenum u) { GLuint b; glGenBuffers(1, &b); glBindBuffer(t, b); glBufferData(t, n, d, u); return b; }

static void gl_start(void)
{
	static const EGLint ca[] = { EGL_SURFACE_TYPE, EGL_PBUFFER_BIT, EGL_RENDERABLE_TYPE, 0x40 /* ES3 */, EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8, EGL_NONE };
	static const EGLint pa[] = { EGL_WIDTH, 16, EGL_HEIGHT, 16, EGL_NONE }, xa[] = { 0x3098, 3, 0x30FB, 1, EGL_NONE };
	EGLDisplay d = eglGetDisplay(EGL_DEFAULT_DISPLAY); EGLConfig c; EGLint n = 0; EGLSurface s; EGLContext x; uint32_t *t, v = 1, i;
	if (d == EGL_NO_DISPLAY || !eglInitialize(d, NULL, NULL)) die("no EGL display (%x)", eglGetError());
	eglBindAPI(EGL_OPENGL_ES_API);
	if (!eglChooseConfig(d, ca, &c, 1, &n) || n < 1) die("no EGL config (%x)", eglGetError());
	s = eglCreatePbufferSurface(d, c, pa); x = eglCreateContext(d, c, EGL_NO_CONTEXT, xa);
	if (x == EGL_NO_CONTEXT || !eglMakeCurrent(d, s, s, x)) die("no GLES 3.1 context (%x)", eglGetError());
	snprintf(sh->gpu, sizeof sh->gpu, "%s, %s", (const char *)glGetString(GL_RENDERER), (const char *)glGetString(GL_VERSION));
	prog[MATH] = link_(compile(GL_COMPUTE_SHADER, S_MATH), 0);
	prog[INTS] = link_(compile(GL_COMPUTE_SHADER, S_INTS), 0);
	prog[MEMORY] = link_(compile(GL_COMPUTE_SHADER, S_MEM), 0);
	prog[SCENE] = link_(compile(GL_VERTEX_SHADER, S_VERT), compile(GL_FRAGMENT_SHADER, S_FRAG));
	out[0] = buffer(GL_SHADER_STORAGE_BUFFER, WORDS * 4, NULL, GL_DYNAMIC_READ);
	out[1] = buffer(GL_SHADER_STORAGE_BUFFER, WORDS * 4, NULL, GL_DYNAMIC_READ);
	seedmem = malloc(MEMW * 4); t = malloc(SIDE * SIDE * 4); if (!seedmem || !t) die("no memory");
	for (i = 0; i < MEMW; i++) seedmem[i] = i * 0x9e3779b1u ^ 0x5bd1e995u;
	mbuf[0] = buffer(GL_SHADER_STORAGE_BUFFER, MEMW * 4, seedmem, GL_STATIC_DRAW);
	mbuf[1] = buffer(GL_SHADER_STORAGE_BUFFER, MEMW * 4, NULL, GL_DYNAMIC_READ);
	mbuf[2] = buffer(GL_SHADER_STORAGE_BUFFER, MEMW * 4, NULL, GL_DYNAMIC_READ);
	pbo = buffer(GL_PIXEL_PACK_BUFFER, SIDE * SIDE * 4, NULL, GL_STREAM_READ); glBindBuffer(GL_PIXEL_PACK_BUFFER, 0);
	for (i = 0; i < SIDE * SIDE; i++) { v ^= v << 13; v ^= v >> 17; v ^= v << 5; t[i] = v; }
	glGenTextures(1, &tex); glBindTexture(GL_TEXTURE_2D, tex); glTexStorage2D(GL_TEXTURE_2D, 11, GL_RGBA8, SIDE, SIDE);
	glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, SIDE, SIDE, GL_RGBA, GL_UNSIGNED_BYTE, t); glGenerateMipmap(GL_TEXTURE_2D); free(t);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR); glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
	glGenRenderbuffers(3, rb); glGenFramebuffers(2, fbo);
	glBindRenderbuffer(GL_RENDERBUFFER, rb[0]); glRenderbufferStorageMultisample(GL_RENDERBUFFER, 4, GL_RGBA8, SIDE, SIDE);
	glBindRenderbuffer(GL_RENDERBUFFER, rb[1]); glRenderbufferStorageMultisample(GL_RENDERBUFFER, 4, GL_DEPTH_COMPONENT24, SIDE, SIDE);
	glBindRenderbuffer(GL_RENDERBUFFER, rb[2]); glRenderbufferStorage(GL_RENDERBUFFER, GL_RGBA8, SIDE, SIDE);
	glBindFramebuffer(GL_FRAMEBUFFER, fbo[0]); glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, rb[0]); glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, rb[1]);
	if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) die("no multisample target");
	glBindFramebuffer(GL_FRAMEBUFFER, fbo[1]); glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, rb[2]);
	if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) die("no target");
	glGenVertexArrays(1, &vao); glBindVertexArray(vao);
	if ((n = glGetError())) die("GL error %x during setup", n);
}

#define U(p, n) glGetUniformLocation(prog[p], n)
static void kick(int k, int slot)                 // start one piece of work without waiting for it
{
	int i, l = sh->loops[k];
	if (k == MATH || k == INTS) {
		glUseProgram(prog[k]); glUniform1i(U(k, "loops"), l);
		glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 0, out[slot]); glDispatchCompute(GRID / 8, GRID / 8, 1);
	} else if (k == MEMORY) {
		glUseProgram(prog[k]);
		for (i = 0; i < l; i++) {
			glUniform1ui(U(k, "k"), i * 7919u);
			glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 0, mbuf[i ? 1 + (i - 1) % 2 : 0]); glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 1, mbuf[1 + i % 2]);
			glDispatchCompute(MEMW / 128, 1, 1); glMemoryBarrier(GL_SHADER_STORAGE_BARRIER_BIT);
		}
	} else {
		glUseProgram(prog[k]); glBindFramebuffer(GL_FRAMEBUFFER, fbo[0]); glViewport(0, 0, SIDE, SIDE);
		glClearColor(0, 0, 0, 1); glDisable(GL_BLEND); glEnable(GL_DEPTH_TEST); glDepthFunc(GL_LEQUAL); glDepthMask(GL_TRUE);
		glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
		glBindTexture(GL_TEXTURE_2D, tex); glUniform1i(U(k, "tex"), 0); glUniform1i(U(k, "loops"), l); glUniform1f(U(k, "alpha"), 1.0f);
		glUniform1i(U(k, "full"), 0); glUniform1f(U(k, "zoff"), 0.0f);
		glDrawArraysInstanced(GL_TRIANGLES, 0, 96 * 32 * 6, 24);
		glUniform1i(U(k, "full"), 1); glDrawArrays(GL_TRIANGLES, 0, 3);
		glUniform1i(U(k, "full"), 0); glUniform1f(U(k, "zoff"), 0.35f); glUniform1f(U(k, "alpha"), 0.45f);
		glEnable(GL_BLEND); glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA); glDepthMask(GL_FALSE);
		glDrawArraysInstanced(GL_TRIANGLES, 0, 96 * 32 * 6, 6);
		glDepthMask(GL_TRUE);
		glBindFramebuffer(GL_READ_FRAMEBUFFER, fbo[0]); glBindFramebuffer(GL_DRAW_FRAMEBUFFER, fbo[1]);
		glBlitFramebuffer(0, 0, SIDE, SIDE, 0, 0, SIDE, SIDE, GL_COLOR_BUFFER_BIT, GL_NEAREST);
		glBindFramebuffer(GL_READ_FRAMEBUFFER, fbo[1]); glBindBuffer(GL_PIXEL_PACK_BUFFER, pbo);
		glReadPixels(0, 0, SIDE, SIDE, GL_RGBA, GL_UNSIGNED_BYTE, 0); glBindBuffer(GL_PIXEL_PACK_BUFFER, 0);
	}
}

static int finish(void)                           // 0 = done, -1 = the GPU doesn't answer
{
	GLsync f; int i; GLenum r;
	glMemoryBarrier(GL_BUFFER_UPDATE_BARRIER_BIT | GL_PIXEL_BUFFER_BARRIER_BIT);
	f = glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
	for (i = 0; i < 40; i++) {
		r = glClientWaitSync(f, GL_SYNC_FLUSH_COMMANDS_BIT, 100000000);
		if (r == GL_ALREADY_SIGNALED || r == GL_CONDITION_SATISFIED) { glDeleteSync(f); return glGetError() ? -1 : 0; }
		if (r == GL_WAIT_FAILED) return -1;
	}
	return -1;
}

static uint32_t *gold(int k) { return k == MATH ? sh->math : k == INTS ? sh->ints : k == MEMORY ? sh->mem : sh->img; }
static size_t words(int k) { return k == MEMORY ? MEMW : k == SCENE ? SIDE * SIDE : WORDS; }

static long check(int k, int slot, int keep)      // number of wrong words, -1 = nothing to read
{
	GLenum t = k == SCENE ? GL_PIXEL_PACK_BUFFER : GL_SHADER_STORAGE_BUFFER; size_t n = words(k), i; uint32_t *g = gold(k), *p; long bad = 0;
	glBindBuffer(t, k == SCENE ? pbo : k == MEMORY ? mbuf[1 + (sh->loops[k] - 1) % 2] : out[slot]);
	p = glMapBufferRange(t, 0, n * 4, GL_MAP_READ_BIT);
	if (!p) { glBindBuffer(t, 0); return -1; }
	if (keep) memcpy(g, p, n * 4);
	else if (memcmp(g, p, n * 4)) for (i = 0; i < n; i++) bad += g[i] != p[i];
	glUnmapBuffer(t); glBindBuffer(t, 0);
	return bad;
}

static int gpu_unit(int k, int keep, double *took)
{
	double t = now(); long b = 0;
	kick(k, 0);
	if (finish() || (b = check(k, 0, keep)) < 0) die("the GPU stopped answering");
	*took = now() - t;
	atomic_store(&sh->beat, now());
	atomic_fetch_add(&sh->runs[k], 1); atomic_fetch_add(&sh->bad[k], b);
	return b != 0;
}

/* memory work and heat in turns until the parent says stop */
static void gpu_child(void)
{
	static const int use[] = { MEMORY, SCENE, MATH }, first[KINDS] = { 60, 60, 2, 4, 1 }, top[KINDS] = { 6000, 6000, 12, 24, 1 };
	int n, i, k; double t, sum;
	prctl(PR_SET_PDEATHSIG, SIGKILL);
	gl_start();
	for (n = 0; n < 3; n++) {                /* about 20 ms per piece, results of the first run count as right */
		k = use[n]; sh->loops[k] = first[k];
		for (i = 0, sum = 1; i < 4; i++) { gpu_unit(k, 1, &t); if (t < sum) sum = t; }
		sh->loops[k] = (int)(first[k] * 0.02 / sum + 0.5);
		if (sh->loops[k] < 1) sh->loops[k] = 1;
		if (sh->loops[k] > top[k]) sh->loops[k] = top[k];
		gpu_unit(k, 1, &t);
	}
	for (k = 0; k < KINDS; k++) { atomic_store(&sh->runs[k], 0); atomic_store(&sh->bad[k], 0); }
	atomic_store(&sh->up, 1);
	for (n = 0; !atomic_load(&sh->quit); n++) {
		gpu_unit(use[n % 4 == 3 ? 0 : n % 4], 0, &t);
		if (atomic_load(&sh->bursts)) usleep(1000 * (10 + n * 7 % 50));      /* long enough to let the GPU switch itself off */
	}
	_exit(0);
}

static pid_t gpu_pid;
static int gpu_start(void)
{
	double end = now() + 20;
	sh = mmap(NULL, sizeof *sh, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0);
	if (sh == MAP_FAILED) { sh = NULL; return -1; }
	if (!(gpu_pid = fork())) { gpu_child(); _exit(0); }
	while (gpu_pid > 0 && now() < end && !atomic_load(&sh->up)) usleep(20000);
	if (gpu_pid > 0 && atomic_load(&sh->up) == 1) return 0;
	say("no GPU load: %s\n", sh->why[0] ? sh->why : "no answer");
	if (gpu_pid > 0) kill(gpu_pid, SIGKILL);
	gpu_pid = 0;
	return -1;
}
static void gpu_stop(void)
{
	int i;
	if (gpu_pid <= 0) return;
	atomic_store(&sh->quit, 1);
	for (i = 0; i < 40; i++) { if (waitpid(gpu_pid, NULL, WNOHANG)) { gpu_pid = 0; return; } usleep(50000); }
	kill(gpu_pid, SIGKILL); gpu_pid = 0;
}
