// InsomniacQ63 GPU lab: finds the fastest stable clock of the Mali-G71 in the Q63i (MT6763T) and the voltage each step needs.
// Runs as root next to q63gpu5.ko (built from q63gpu.c). Clock and voltage live in chip registers and are gone after a restart. While the test runs, the
// bootloader's off-mode-charge setting is 0, so that a phone that froze starts Android again and not the charging screen. A small
// Magisk start script puts the setting back at that start and saves the crash record, then removes itself.
//
// 1. supply only: the GPU stays at its stock clock, the voltage goes up, memory and GPU get checked at every step
// 2. at a few voltages the clock climbs until the GPU gives up, that gives the voltage every clock needs
// 3. every clock runs longer with a margin, and with real speed changes
#define _GNU_SOURCE
#include <EGL/egl.h>
#include <GLES3/gl31.h>
#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <pthread.h>
#include <signal.h>
#include <stdarg.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/prctl.h>
#include <sys/reboot.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define REPORT "/data/local/tmp/insomniac_gpulab.txt"
#define HOME   "/data/adb/insomniac"
#define KMSG   "/data/local/tmp/insomniac_gpulab_kmsg.txt"
#define CRASH  "/data/local/tmp/insomniac_gpulab_crash.txt"
#define STATE  HOME "/gpulab5.state"
#define PIDF   HOME "/gpulab.pid"
#define DIR    "/data/local/tmp"
#define AFTER  "/data/adb/service.d/q63_gpulab.sh"
#define SYS    "/sys/kernel/q63gpu"
#define POLICY "/sys/class/misc/mali0/device/power_policy"
#define PARA   "/dev/block/by-name/para"

#define TOP_UV 1100000                   // the CPU cores get 1118.75 mV from the factory
enum { MATH, INTS, MEMORY, SCENE, MIX, KINDS };
static const char *kname[] = { "math", "integer", "memory", "graphics", "graphics + math" };
#define GRID   256
#define WORDS  (GRID * GRID)
#define MEMW   (2 << 20)                 // 8 MB
#define SIDE   1024
#define ALL_KINDS ((1u << nkinds) - 1)
enum { WAIT, RUN, LEAVE };

static struct shared {
	atomic_int cmd, up, done, quit, seq;     // done = seq << 8 | 1 clean, 2 wrong values, 3 the GPU doesn't answer
	_Atomic double beat;
	double secs; unsigned kinds;
	int loops[KINDS], have_gold;
	long checks[KINDS], bad[KINDS]; double ms[KINDS];
	char why[200], gpu[100];
	int m_khz, m_uv;                 // test mode on the build machine
	uint32_t math[WORDS], ints[WORDS], mem[MEMW], img[SIDE * SIDE];
} *sh;
static FILE *rep;
static int mock, nkinds = KINDS;                 // the build machine can leave the graphics out

static double now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec + t.tv_nsec * 1e-9; }
static void ms(int n) { struct timespec t = { n / 1000, (n % 1000) * 1000000L }; nanosleep(&t, NULL); }
static void beat(void) { atomic_store(&sh->beat, now()); }

static void say(const char *f, ...)
{
	va_list a;
	va_start(a, f); vprintf(f, a); va_end(a); fflush(stdout);
	if (!rep) return;
	va_start(a, f); vfprintf(rep, f, a); va_end(a);
	fflush(rep); fsync(fileno(rep));
}

static int put(const char *p, const char *s)
{
	int fd = open(p, O_WRONLY), r;
	if (fd < 0) return -1;
	r = write(fd, s, strlen(s)); r = r < 0 ? -errno : 0;
	close(fd);
	return r;
}

static int get(const char *p, char *b, int n)
{
	int fd = open(p, O_RDONLY), r, k = 0;
	if (fd < 0) { b[0] = 0; return -1; }
	while (k < n - 1 && (r = read(fd, b + k, n - 1 - k)) > 0) k += r;
	close(fd);
	b[k] = 0;
	return k;
}

/* ================= the GPU side, runs in a process of its own ================= */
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

static double mock_need(int khz) { return khz <= 1150000 ? 0 : 793750 + (khz - 1150000) * 0.55; }

static long unit(int k, int keep, double *took)   // one piece of work with its check
{
	double t = now(), short_ = mock ? mock_need(sh->m_khz) - sh->m_uv : 0; long a, b = 0;
	if (k == MIX) { kick(SCENE, 0); glFlush(); kick(MATH, 1); glFlush(); } else kick(k, 0);
	if (finish()) return -1;
	*took = now() - t;
	if (mock) *took *= 770000.0 / (sh->m_khz ? sh->m_khz : 770000);
	a = check(k == MIX ? SCENE : k, 0, keep);
	if (k == MIX) b = check(MATH, 1, 0);
	if (!keep && short_ > (getenv("LAB_HANG") ? 0 : 35000)) { say("   (mock hang)\n"); for (;;) pause(); }
	if (!keep && short_ > 0) a += 3;
	return a < 0 || b < 0 ? -1 : a + b;
}

static void cpu_truth(void)                       // the integer and memory work can be checked against the CPU
{
	uint32_t i, l, x[4], y[4], *a = seedmem, *b = malloc(MEMW * 4), *c = malloc(MEMW * 4), *t; int j, p;
	static const uint32_t K[4] = { 0x9e3779b1u, 0x85ebca77u, 0xc2b2ae3du, 0x27d4eb2fu };
	if (!b || !c) die("no memory");
	for (i = 0; i < WORDS; i++) {
		for (j = 0; j < 4; j++) x[j] = i * K[j] + j + 1;
		for (l = 0; l < (uint32_t)sh->loops[INTS]; l++) {
			for (j = 0; j < 4; j++) y[j] = x[j] * 0x2545f491u + x[(j + 1) & 3];
			for (j = 0; j < 4; j++) { y[j] ^= y[j] >> 15; y[j] = ((y[j] << 7) | (y[j] >> 25)) + l; }
			for (j = 0; j < 4; j++) x[j] = y[j] * 0x5bd1e995u ^ y[(j + 2) & 3];
		}
		if (sh->ints[i] != (x[0] ^ x[1] ^ x[2] ^ x[3])) die("the GPU's integer results are wrong at stock speed");
		if (!(i & 4095)) beat();
	}
	for (p = 0; p < sh->loops[MEMORY]; p++) {
		for (i = 0; i < MEMW; i++) { uint32_t v = a[(i * 0x9e3779b1u + p * 7919u) & (MEMW - 1)]; b[i] = v * 0x85ebca77u + (v >> 13) + i; }
		beat(); t = a == seedmem ? c : a; a = b; b = t;
	}
	if (memcmp(a, sh->mem, MEMW * 4)) die("the GPU's memory results are wrong at stock speed");
	free(b); free(a);
}

static void worker(void)
{
	static const int first[KINDS] = { 60, 60, 2, 4, 1 }, top[KINDS] = { 6000, 6000, 12, 24, 1 }; int k, i, last; double t, sum;
	prctl(PR_SET_PDEATHSIG, SIGKILL);
	setpriority(PRIO_PROCESS, 0, -8);
	gl_start(); beat();
	if (!sh->have_gold) {
		for (k = 0; k < MIX && k < nkinds; k++) {   // about 20 ms per piece at stock speed
			sh->loops[k] = first[k];
			for (i = 0, sum = 1; i < 4; i++) { if (unit(k, 1, &t)) die("%s doesn't run at stock speed", kname[k]); if (t < sum) sum = t; beat(); }
			sh->loops[k] = (int)(first[k] * (mock ? 0.004 : 0.02) / sum + 0.5);
			if (sh->loops[k] < 1) sh->loops[k] = 1;
			if (sh->loops[k] > top[k]) sh->loops[k] = top[k];
			if (unit(k, 1, &t)) die("%s doesn't run at stock speed", kname[k]);
		}
		cpu_truth();
	}
	for (k = 0; k < nkinds; k++) for (i = 0; i < (sh->have_gold ? 1 : 4); i++) {
		long b = unit(k, 0, &t);
		beat();
		if (b) die("%s gives different results at stock speed (%ld)", kname[k], b);
	}
	sh->have_gold = 1;
	last = atomic_load(&sh->seq);
	atomic_store(&sh->up, 1);
	for (;;) {
		int c = atomic_load(&sh->cmd);
		if (c == LEAVE) _exit(0);
		beat();
		if (c != RUN || atomic_load(&sh->seq) == last) { ms(1); continue; }
		last = atomic_load(&sh->seq);
		double end = now() + sh->secs; long bad = 0; int n = 0;
		memset(sh->checks, 0, sizeof sh->checks); memset(sh->bad, 0, sizeof sh->bad); memset(sh->ms, 0, sizeof sh->ms); sh->why[0] = 0;
		while (now() < end && atomic_load(&sh->cmd) == RUN && !bad) {
			k = n++ % nkinds;
			if (!(sh->kinds >> k & 1)) continue;
			bad = unit(k, 0, &t); beat();
			sh->checks[k]++; sh->ms[k] += t * 1000;
			if (bad) { sh->bad[k] += bad > 0 ? bad : 1; if (bad < 0) snprintf(sh->why, sizeof sh->why, "the GPU stopped answering in %s", kname[k]); else snprintf(sh->why, sizeof sh->why, "%ld wrong values in %s", bad, kname[k]); }
		}
		atomic_store(&sh->done, last << 8 | (bad < 0 ? 3 : bad ? 2 : 1));
	}
}

/* ================= memory check by the CPU ================= */
struct mj { uint64_t *p; size_t n; double end; long bad, rounds; int id; pthread_t t; };
static void *memjob(void *q)
{
	struct mj *j = q; size_t i; uint64_t s = 0x9e3779b97f4a7c15ull * (j->id + 1), v;
	while (now() < j->end) {
		s = s * 6364136223846793005ull + 1442695040888963407ull;
		for (i = 0; i < j->n; i++) j->p[i] = (i * 0x9e3779b97f4a7c15ull) ^ s;
		for (i = 0; i < j->n; i++) { v = (i * 0x9e3779b97f4a7c15ull) ^ s; j->bad += j->p[i] != v; j->p[i] = ~v; }
		for (i = 0; i < j->n; i++) j->bad += j->p[i] != ~((i * 0x9e3779b97f4a7c15ull) ^ s);
		j->rounds++;
	}
	return NULL;
}

static long ram_check(double secs)                // wrong 64-bit words
{
	struct mj j[4]; int i; long bad = 0; size_t n = mock ? 1 << 20 : 4 << 20;
	uint64_t *m = mmap(NULL, 4 * n * 8, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	if (m == MAP_FAILED) return 0;
	for (i = 0; i < 4; i++) { j[i] = (struct mj){ .p = m + i * n, .n = n, .end = now() + secs, .id = i }; pthread_create(&j[i].t, NULL, memjob, &j[i]); }
	for (i = 0; i < 4; i++) { pthread_join(j[i].t, NULL); bad += j[i].bad; }
	munmap(m, 4 * n * 8);
	return bad;
}

/* ================= notes that survive a freeze ================= */
static const char *state_file(void) { return mock ? getenv("LAB_MOCK") : STATE; }

static void mark(const char *t)                    // a line in the kernel's own log, so the two can be compared
{
	char b[200]; int fd;
	if (mock || (fd = open("/dev/kmsg", O_WRONLY)) < 0) return;
	snprintf(b, sizeof b, "<3>gpulab: %s", t);
	if (write(fd, b, strlen(b)) < 0) {}
	close(fd);
}

static void note(const char *f, ...)
{
	va_list a; int fd = open(state_file(), O_WRONLY | O_CREAT | O_APPEND, 0600); char b[128]; int n;
	va_start(a, f); n = vsnprintf(b, sizeof b, f, a); va_end(a);
	mark(b);
	if (fd >= 0) { if (write(fd, b, n) < 0) {} fsync(fd); close(fd); }
}

static void recorder(void)                         // copies new kernel messages to a file, ends with its parent
{
	int k = open("/dev/kmsg", O_RDONLY | O_NONBLOCK), f = open(KMSG, O_WRONLY | O_CREAT | O_APPEND, 0644), n, fresh; long total = 0; char b[8192];
	prctl(PR_SET_PDEATHSIG, SIGKILL);
	if (k < 0 || f < 0) _exit(1);
	lseek(k, 0, SEEK_END);
	for (;;) {
		for (fresh = 0; total < 16 << 20; ) {
			n = read(k, b, sizeof b);
			if (n < 0 && errno == EPIPE) continue;    // the kernel was faster
			if (n <= 0) break;
			if (write(f, b, n) == n) { total += n; fresh = 1; }
		}
		if (fresh) fdatasync(f);
		ms(60);
	}
}

/*
 * The bootloader's settings: 16 KB at 128 KB in "para", a signature at both ends and the sum of all bytes in between.
 * off-mode-charge decides if a phone that starts with a cable plugged in shows the charging screen (1) or starts Android (0).
 */
static int offmode(int on)                         // 0 = is set
{
	static const char sig[8] = "ENV_v1", key[] = "off-mode-charge="; uint8_t e[0x4000], c[0x4000]; uint32_t sum = 0, old; int fd, i, r = -1;
	const char *file = mock ? getenv("LAB_PARA") : PARA;
	if (!file) return 0;
	if ((fd = open(file, O_RDWR)) < 0) return -1;
	if (pread(fd, e, sizeof e, 0x20000) == sizeof e && !memcmp(e, sig, 8) && !memcmp(e + 0x3ff4, sig, 8)) {
		for (i = 8; i < 0x3ff4; i++) sum += e[i];
		memcpy(&old, e + 0x3ffc, 4);
		for (i = 8; old == sum && i < 0x3ff4 && (e[i] || e[i + 1]); i++) {
			if ((i > 8 && e[i - 1]) || memcmp(e + i, key, sizeof key - 1) || e[i + sizeof key]) continue;
			i += sizeof key - 1;
			if (e[i] != '0' && e[i] != '1') break;
			if (e[i] == '0' + on) { r = 0; break; }
			sum += '0' + on - e[i]; e[i] = '0' + on; memcpy(e + 0x3ffc, &sum, 4);
			if (pwrite(fd, e, sizeof e, 0x20000) == sizeof e && !fsync(fd) && pread(fd, c, sizeof c, 0x20000) == sizeof c && !memcmp(e, c, sizeof e)) r = 0;
			break;
		}
	}
	close(fd);
	return r;
}

/* ================= the kernel part ================= */
static struct { int khz, clock, vcore, sram, ram, tb, tl, tg, tmax; char trip[32], fail[64], raw[1200]; } st;

static int resting;                                // 1 = the supply is at its low level between two steps

static int look(void)
{
	char *p;
	if (mock) { st.khz = sh->m_khz; st.clock = sh->m_khz ? sh->m_khz : 770000; st.vcore = sh->m_khz ? sh->m_uv : 725000; st.sram = 906250; st.ram = 1859; st.tg = 45; st.tb = 47; st.tl = 44; strcpy(st.trip, "none"); return 0; }
	if (get(SYS "/state", st.raw, sizeof st.raw) <= 0) return -1;
	sscanf(st.raw, "want %d", &st.khz);
	if ((p = strstr(st.raw, "clock "))) sscanf(p, "clock %d", &st.clock);
	if ((p = strstr(st.raw, "vcore "))) sscanf(p, "vcore %d sram %d", &st.vcore, &st.sram);
	if ((p = strstr(st.raw, "\nram "))) sscanf(p, "\nram %d", &st.ram);
	if ((p = strstr(st.raw, "temp "))) sscanf(p, "temp %d %d %d max %d", &st.tb, &st.tl, &st.tg, &st.tmax);
	if ((p = strstr(st.raw, "trip "))) sscanf(p, "trip %31[^\n]", st.trip);
	if ((p = strstr(st.raw, "\nfail "))) sscanf(p, "\nfail %63[^\n]", st.fail);
	return 0;
}

static int base_uv = 793750;                       // the shared supply's own high level
static int fast = 1;                               // 1 = the RAM runs at 1866, 0 = at 1600 like the GPU normally asks for

static int fix(int khz, int uv)
{
	char b[64]; const char *d;
	if (mock) {
		sh->m_khz = khz; sh->m_uv = uv;
		if (khz && (d = getenv(fast ? "LAB_FREEZE" : "LAB_FREEZE_SLOW")) && uv >= atoi(d)) { say("   (mock freeze)\n"); kill(getpid(), SIGKILL); }
		if (khz && uv && (d = getenv("LAB_REFUSE")) && uv >= atoi(d)) { static int n; strcpy(st.fail, "mock"); if (!getenv("LAB_REFUSE_N") || n++ < atoi(getenv("LAB_REFUSE_N"))) return -16; }
		return 0;
	}
	resting = khz && !uv;
	snprintf(b, sizeof b, khz ? "%d %d %d" : "0", khz, uv, fast);
	return put(SYS "/fix", b);
}

static int hold(int khz, int uv)                   // a refused step gets some more chances
{
	int i, r = 0;
	for (i = 0; i < 5 && (!i || r); i++) { if (i) ms(mock ? 20 : 400); if ((r = fix(khz, uv))) look(); }
	return r;
}

/* ================= one test ================= */
static pid_t wpid;
static int afraid;                                 // a hung GPU took the phone down before
static double base_ms[KINDS];
enum { PASS = 'P', FAIL = 'F', HANG = 'G', HOT = 'H', QUIT = 'Q', DEAD = 'D', DOWN = 'C' };

static int reap(double secs)
{
	double e = now() + secs; int s;
	while (wpid > 0) { if (waitpid(wpid, &s, WNOHANG) == wpid) { wpid = 0; return 0; } if (now() > e) return -1; ms(20); }
	return 0;
}

static int worker_down(void)
{
	if (!wpid) return 0;
	atomic_store(&sh->cmd, LEAVE);
	if (!reap(mock ? 0.3 : 2)) return 0;
	kill(wpid, SIGKILL);
	return reap(25);
}

static int worker_up(void)
{
	double e; int s;
	if (wpid) return 0;
	atomic_store(&sh->cmd, WAIT); atomic_store(&sh->up, 0); beat();
	wpid = fork();
	if (!wpid) { if (rep) rep = NULL; worker(); _exit(0); }
	e = now() + (sh->have_gold ? 25 : 90);
	while (!atomic_load(&sh->up) && now() < e) {
		if (waitpid(wpid, &s, WNOHANG) == wpid) { wpid = 0; if (!sh->why[0]) snprintf(sh->why, sizeof sh->why, "the test process ended (%x)", s); return -1; }
		ms(20);
	}
	if (atomic_load(&sh->up) == 1) return 0;
	if (atomic_load(&sh->up) == 0) snprintf(sh->why, sizeof sh->why, "the GPU doesn't start");
	worker_down();
	return -1;
}

static void work(double secs, unsigned kinds) { sh->secs = secs; sh->kinds = kinds; beat(); atomic_fetch_add(&sh->seq, 1); atomic_store(&sh->cmd, RUN); }
static int result(void) { int d = atomic_load(&sh->done); return d >> 8 == atomic_load(&sh->seq) ? d & 255 : 0; }   // 0 = still at it
static int silent(void) { return now() - atomic_load(&sh->beat) > (mock ? 0.6 : 2.5); }

static void cool(int below)
{
	double e = now() + 60;
	while (!look() && (st.tg > below || st.tb > below + 5 || st.tl > below + 5) && now() < e && !atomic_load(&sh->quit)) ms(500);
}

/* hold one step while the GPU works; jump: between this step and stock speed all the time */
static int trial(int khz, int uv, double secs, unsigned kinds, int jump, char *txt, size_t len)
{
	int r = PASS, n = 0, t = 0, e, tries, vmin = 1 << 30, top = 0; double t0; size_t k;
	for (tries = 0; worker_up(); tries++) if (tries == 2) { snprintf(txt, len, "the GPU doesn't recover (%s)", sh->why); return DEAD; }
	cool(52);
	if (atomic_load(&sh->quit)) return QUIT;
	if ((e = hold(khz, uv))) { snprintf(txt, len, "the step wasn't accepted: %s (%d)", st.fail, e); return HOT; }
	work(secs, kinds); t0 = now();
	while (!result()) {
		ms(jump ? 35 : 80);
		if (jump) { n++; if (n % 8 == 7 ? fix(390000, 0) : n & 1 ? fix(770000, uv) : fix(khz, uv)) { r = HOT; break; } }
		look();
		if (!(n & 1) && !resting) { if (st.clock > top) top = st.clock; if (st.vcore < vmin) vmin = st.vcore; }   // the meter reads 0 while the GPU rests
		if (st.tg > t) t = st.tg;
		if (strcmp(st.trip, "none")) { r = HOT; break; }
		if (atomic_load(&sh->quit)) { r = QUIT; break; }
		if (silent()) { r = HANG; break; }
	}
	fix(0, 0);
	t0 = now() - t0;
	atomic_store(&sh->cmd, WAIT);
	if (r == PASS) { e = result(); if (e == 2) r = FAIL; if (e == 3) r = HANG; }
	if (r == HANG && afraid) { snprintf(txt, len, "the GPU stopped answering after %.1f s, GPU %d C", t0, t); return r; }
	if (r == HANG) { double w = now() + (mock ? 0.5 : 6); mark("the GPU hangs"); while (now() - atomic_load(&sh->beat) > 0.5 && now() < w) ms(50); }
	if ((r == FAIL || r == HANG) && worker_down()) { snprintf(txt, len, "the GPU hangs and the driver can't end the test process"); return DEAD; }
	if (r == PASS) {
		k = snprintf(txt, len, "clean for %.1f s", t0);
		if (top) k += snprintf(txt + k, len - k, ", measured %.0f MHz", top / 1000.0);
		if (base_ms[MATH] && sh->checks[MATH] && !jump) k += snprintf(txt + k, len - k, ", %.2fx the stock speed", base_ms[MATH] / (sh->ms[MATH] / sh->checks[MATH]));
		snprintf(txt + k, len - k, ", GPU %d C", t);
	} else if (r == HOT) snprintf(txt, len, "stopped after %.1f s: %s, GPU %d C", t0, strcmp(st.trip, "none") ? st.trip : st.fail, t);
	else if (r != QUIT) snprintf(txt, len, "%s after %.1f s, GPU %d C", sh->why[0] ? sh->why : "the GPU stopped answering", t0, t);
	if (vmin < uv - 100) say("   note: the supply was only at %.2f mV\n", vmin / 1000.0);
	return r;
}

/* ================= results so far ================= */
static struct res { char k; int khz, uv; char r; } R[600];
static int nr, crashes;
static char hung[64], boot[64];                    // the start of the phone in which the GPU hung, and this one

static int load(void)                              // 1 = an older run ended early and can go on
{
	FILE *f = fopen(state_file(), "r"); char l[128]; struct res x; int fin = 0;
	nr = crashes = 0;
	if (mock) snprintf(boot, sizeof boot, "%d", getppid()); else get("/proc/sys/kernel/random/boot_id", boot, sizeof boot);
	boot[strcspn(boot, "\n")] = 0;
	if (!f) return 0;
	while (fgets(l, sizeof l, f)) {
		if (!strncmp(l, "END", 3)) fin = 1;
		if (sscanf(l, "BOOT %63s", hung) == 1) continue;
		if (sscanf(l, "%c %d %d %c", &x.k, &x.khz, &x.uv, &x.r) != 4) continue;
		if (x.r == '?') { if (nr < 600) R[nr++] = x; } else if (nr) R[nr - 1].r = x.r;
	}
	fclose(f);
	for (int i = 0; i < nr; i++) if (R[i].r == '?') { R[i].r = DOWN; crashes++; if (R[i].k == 'R') afraid = 1; }
	return nr && !fin;
}

static const char *what_was(struct res *x)
{
	static char b[120];
	if (strchr("VMSRA", x->k)) snprintf(b, sizeof b, "%s at %.2f mV%s", x->k == 'V' ? "raising the supply" : x->k == 'A' ? "raising the cache supply" : x->k == 'M' ? "memory check" : x->k == 'S' ? "supply level switching with GPU and memory busy" : "stock speed after a GPU hang", x->uv / 1000.0, x->k == 'R' ? "" : x->khz ? ", RAM 1600" : ", RAM 1866");
	else snprintf(b, sizeof b, "%d MHz at %.2f mV%s", x->khz / 1000, x->uv / 1000.0, x->k == 'J' ? " with speed jumps" : "");
	return b;
}

static int seen(char k, int khz, int uv) { int i, r = 0; for (i = 0; i < nr; i++) if (R[i].k == k && R[i].khz == khz && R[i].uv == uv && R[i].r != HOT && R[i].r != DEAD && R[i].r != QUIT) r = R[i].r; return r; }

static int done_(char k, int khz, int uv, int r) { note("%c %d %d %c\n", k, khz, uv, r); if (nr < 600) R[nr++] = (struct res){ k, khz, uv, r }; return r; }

static void restart(const char *why)               // never comes back
{
	int i; pid_t p;
	say("%s The phone restarts itself now. When it's back, give the same start command again, it goes on from here.\nRESTART\n", why);
	mark("restart");
	if (mock) exit(0);
	ms(700);
	p = fork();
	if (!p) { sync(); _exit(0); }
	for (i = 0; i < 15 && !waitpid(p, NULL, WNOHANG); i++) ms(100);
	put("/proc/sysrq-trigger", "b");
	ms(500);
	reboot(RB_AUTOBOOT);
	for (;;) pause();
}

/* everything at stock right after a hang: is it the hang that takes the phone down? */
static int recovered(void)
{
	double e = now() + (mock ? 0.5 : 7); int r = PASS;
	note("BOOT %s\n", strcpy(hung, boot));
	if (afraid) restart("The GPU hung, that's how the edge looks. A hung GPU took the phone down before.");
	say("   after the hang, everything at stock for some seconds: ");
	note("R 0 %d ?\n", base_uv);
	if (mock && getenv("LAB_AFTER")) kill(getpid(), SIGKILL);
	if (worker_up()) { done_('R', 0, base_uv, DEAD); restart("the GPU doesn't come back."); }
	while (now() < e && r == PASS) {
		work(mock ? 0.2 : 1.2, ALL_KINDS);
		while (!result() && !silent()) { look(); ms(80); }
		atomic_store(&sh->cmd, WAIT);
		if (result() != 1) r = FAIL;
		ms(mock ? 50 : 500);                  // the GPU's power goes off and on again
	}
	done_('R', 0, base_uv, r);
	if (r != PASS) restart("the GPU isn't itself any more.");
	say("fine\n");
	return r;
}

static int step(char k, int khz, int uv, double secs, int jump)
{
	char txt[300]; int r = seen(k, khz, uv), n;
	if (r) { say("%d MHz at %.2f mV%s: %s\n", khz / 1000, uv / 1000.0, jump ? ", jumping" : "", r == PASS ? "passed before" : r == DOWN ? "the phone went down here" : "failed before"); return r; }
	for (n = 0; ; n++) {
		if (atomic_load(&sh->quit)) return QUIT;
		say("%d MHz at %.2f mV%s: ", khz / 1000, uv / 1000.0, jump ? ", with speed and supply changes" : "");
		note("%c %d %d ?\n", k, khz, uv); txt[0] = 0;
		r = trial(khz, uv, secs, ALL_KINDS, jump, txt, sizeof txt);
		done_(k, khz, uv, r);
		say("%s\n", r == QUIT ? "stopped by hand" : txt);
		if (r == HANG) recovered();
		if (r == DEAD) { note("BOOT %s\n", boot); restart("The GPU needs a fresh start."); }
		if (r != HOT || n == 2) return r;
		cool(45);
	}
}

/* ================= the supply alone ================= */
static const int volts[] = { 818750, 868750, 893750, 918750, 943750, 968750, 993750, 1018750, 1043750, 1068750, 1093750, 1118750 };
#define NV ((int)(sizeof volts / sizeof *volts))

static int lows, refused;                          // how often the supply really went down, and how often a change was refused

static long ram_child(double secs, int uv, int jumps) // memory check by the CPU while the supply is up; -1 = it didn't end
{
	long *bad = mmap(NULL, 4096, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0), r; int s, n = 0; double e = now() + 15; pid_t p;
	*bad = -1; lows = refused = 0;
	p = fork();
	if (!p) { *bad = ram_check(mock ? 0.1 : secs); _exit(0); }
	while (waitpid(p, &s, WNOHANG) != p) {
		look();
		if (jumps) { n++; if (n & 1 ? fix(390000, 0) : fix(770000, uv)) refused++; if (n & 1) { look(); lows += mock || st.vcore < 750000; } }
		ms(jumps ? 60 : 80);
		if (now() > e) { kill(p, SIGKILL); waitpid(p, &s, 0); break; }
	}
	r = *bad;
	munmap(bad, 4096);
	return r;
}

/* V: only the voltage goes up. M: the CPU checks memory meanwhile. S: the GPU works too, and the voltage goes up and down */
static int volt(int uv)
{
	int v = !fast, i, r, low = 1 << 30; long bad = 0;
	if ((r = seen('S', v, uv))) return r;
	if ((r = seen('M', v, uv)) && r != PASS) return r;
	if ((r = seen('V', v, uv)) && r != PASS) return r;
	if (worker_up()) { say("the GPU doesn't start: %s\n", sh->why); return DEAD; }
	cool(55);
	say("%.2f mV: ", uv / 1000.0);
	note("V %d %d ?\n", v, uv);
	if ((i = hold(770000, uv))) { say("not accepted: %s (%d)\n", st.fail, i); return done_('V', v, uv, HOT); }
	for (i = 0; i < (mock ? 1 : 6); i++) { ms(50); look(); if (st.vcore < low) low = st.vcore; }
	done_('V', v, uv, PASS);
	say("%s, ", low >= uv - 100 ? "steady" : "NOT REACHED");
	note("M %d %d ?\n", v, uv);
	bad = ram_child(0.7, uv, 0);
	done_('M', v, uv, r = bad ? FAIL : PASS);
	if (r == PASS) {
		say("memory clean, ");
		note("S %d %d ?\n", v, uv);
		hold(770000, uv); work(mock ? 0.2 : 1.6, ALL_KINDS);
		bad = ram_child(0.9, uv, 1);
		hold(770000, uv);
		while (!result() && !silent()) { look(); ms(50); }
		atomic_store(&sh->cmd, WAIT);
		if (bad || result() != 1) r = FAIL;
		done_('S', v, uv, r);
	}
	fix(0, 0);
	if (r == PASS) { say("GPU clean while the supply goes down and up %d times, GPU %d C, CPU %d C", lows, st.tg, st.tb); say(refused ? " (%d changes refused)\n" : "\n", refused); }
	else if (bad) say("%ld WRONG VALUES IN MEMORY\n", bad);
	else { say("the GPU is wrong at stock speed: %s\n", sh->why); worker_down(); }
	return r;
}

#define PLAIN 893750                               // up to here the cache supply (906.25 mV) stays above the logic
static int follow;                                 // 1 = the cache supply goes up together with the logic

static int cache_supply(void)                      // 1 = it can go up
{
	static const int to[] = { 818750, 893750 };
	int i, r = PASS; long bad;
	if (follow) return 1;
	if (seen('A', 0, to[0]) && seen('A', 0, to[0]) != PASS) return 0;
	if (seen('A', 0, to[1]) && seen('A', 0, to[1]) != PASS) return 0;
	put(SYS "/sram", "1");
	for (i = 0; i < 2 && r == PASS; i++) {
		if (seen('A', 0, to[i]) == PASS) continue;
		say("cache supply up by %.0f mV: ", (to[i] - base_uv) / 1000.0);
		note("A 0 %d ?\n", to[i]);
		if (hold(770000, to[i])) r = FAIL;
		else { ms(100); look(); bad = ram_child(0.7, to[i], 0); r = bad || (!mock && st.sram < 906250 + to[i] - base_uv - 100) ? FAIL : PASS; }
		done_('A', 0, to[i], r);
		fix(0, 0);
		say(r == PASS ? "%.2f mV, memory clean\n" : "doesn't work (%.2f mV)\n", st.sram / 1000.0);
	}
	if (r != PASS) { put(SYS "/sram", "0"); return 0; }
	return follow = 1;
}

static int can[2], cannot[2];                      // highest supply that passed and lowest that didn't, for RAM 1600 and 1866

static int supply_to(int uv)                       // 1 = the supply can go there, 0 = it can't, -1 = no answer
{
	int i, r, before = 0;
	for (i = 0; i < NV && volts[i] <= uv; i++) {
		if (cannot[fast] && volts[i] >= cannot[fast]) break;
		if (volts[i] <= can[fast]) continue;
		if (atomic_load(&sh->quit)) return -1;
		if (volts[i] > PLAIN && !cache_supply()) { cannot[0] = cannot[1] = volts[i]; say("Without it %.2f mV is the most the GPU can get.\n", PLAIN / 1000.0); break; }
		r = seen('S', !fast, volts[i]);
		if (r == PASS) before = 1; else r = volt(volts[i]);
		if (r == DEAD) return -1;
		if (r == PASS) { can[fast] = volts[i]; continue; }
		cannot[fast] = volts[i];
		say("%.2f mV with the RAM at %d: %s\n", volts[i] / 1000.0, fast ? 1866 : 1600, r == DOWN ? "the phone went down here" : r == HOT ? "refused" : "doesn't work");
	}
	if (before) say("Up to %.2f mV: checked before, clean\n", can[fast] / 1000.0);
	return !cannot[fast] || uv <= can[fast];
}

/* ================= the whole run ================= */
static const int ladder[] = { 850, 900, 950, 1000, 1050, 1100, 1150, 1200, 1250, 1300, 1350, 1400, 1450, 1500 };
static const int points[] = { 843750, 893750, 968750, 1043750, 1093750 };
#define NL ((int)(sizeof ladder / sizeof *ladder))
#define NP ((int)(sizeof points / sizeof *points))
#define MARGIN 25000

static struct { int uv, khz; } edge[NP + 1];       // the fastest clock that stayed clean for some seconds at a voltage
static int ne;

static int batt(void) { char b[32]; return get("/sys/class/power_supply/battery/capacity", b, sizeof b) > 0 ? atoi(b) : 100; }

static int stock_speed(void)                       // how long each kind of work takes
{
	int k;
	if (worker_up()) return -1;
	cool(50);
	if (hold(770000, base_uv)) return -1;
	ms(50);
	work(mock ? 0.5 : 2.5, ALL_KINDS);
	while (!result() && !silent()) { ms(80); look(); }
	atomic_store(&sh->cmd, WAIT); fix(0, 0);
	if (result() != 1) { say("not clean: %s\n", sh->why); return -1; }
	say("770 MHz, Vcore %.2f mV, RAM %d:", st.vcore / 1000.0, st.ram);
	for (k = 0; k < KINDS; k++) { base_ms[k] = sh->checks[k] ? sh->ms[k] / sh->checks[k] : 0; say(" %s %.1f ms%s", kname[k], base_ms[k], k == KINDS - 1 ? "\n" : ","); }
	return 0;
}

static int need(int khz)                           // voltage for a clock: along the measured edges, plus the margin
{
	int i = 1, uv;
	if (ne < 2) return khz <= 1050000 ? base_uv : 0;
	while (i < ne - 1 && khz > edge[i].khz) i++;
	if (khz > edge[ne - 1].khz) return 0;
	uv = edge[i - 1].uv + (int)((double)(khz - edge[i - 1].khz) * (edge[i].uv - edge[i - 1].uv) / (edge[i].khz - edge[i - 1].khz)) + MARGIN;
	uv = (uv + 6249) / 6250 * 6250;
	return uv < base_uv ? base_uv : uv;
}

static int climb(void)                             // QUIT or PASS
{
	int p, v, f, r, best, crawl, last = 0;
	edge[0].uv = base_uv; edge[0].khz = 1150000; ne = 1;   // from the first test: 1150 clean for 3 s, 1200 hangs, 850 to 1100 clean for good
	say("%.2f mV carries 1150 MHz for a few seconds (known from the first test)\n", base_uv / 1000.0);
	for (p = 0; p < NP && !last; p++) {
		v = points[p]; r = supply_to(v);
		if (r < 0) break;
		if (!r) { v = can[fast]; last = 1; if (v < edge[ne - 1].uv + 12500) break; }
		for (best = 0, f = edge[ne - 1].khz + 25000; f <= 1525000; f += 25000) {
			r = step('T', f, v, mock ? 0.3 : 2.5, 0);
			if (r == QUIT) return QUIT;
			if (r == HOT) { say("=> no further (%s)\n", strcmp(st.trip, "none") ? st.trip : st.fail); return PASS; }
			if (r != PASS) break;
			best = f;
		}
		if (!best) { say("=> %.2f mV don't carry more than before, voltage doesn't help any further\n", v / 1000.0); break; }
		crawl = best - edge[ne - 1].khz < 50000;
		edge[ne].uv = v; edge[ne++].khz = best;
		say("=> %.2f mV carries %d MHz\n", v / 1000.0, best / 1000);
		if (best >= 1500000 || crawl) break;
	}
	return atomic_load(&sh->quit) ? QUIT : PASS;
}

static int finals(int *fin)                        // QUIT or PASS
{
	int i, v, n, r;
	for (i = 0; i < NL; i++) {
		if (ladder[i] <= 1050) { fin[i] = base_uv; continue; }   // 8 s and 4 s of jumps passed in the first test, 100 MHz away from the edge
		if (!(v = need(ladder[i] * 1000))) continue;
		for (n = 0; n < 4 && v <= TOP_UV; n++, v += 12500) {
			if (supply_to(v) != 1) return atomic_load(&sh->quit) ? QUIT : PASS;
			r = step('L', ladder[i] * 1000, v, mock ? 0.4 : 8, 0);
			if (r == PASS) r = step('J', ladder[i] * 1000, v, mock ? 0.4 : 4, 1);
			if (r == PASS) { fin[i] = v; break; }
			if (r == QUIT) return QUIT;
			if (r == HOT) { say("=> no further (%s)\n", strcmp(st.trip, "none") ? st.trip : st.fail); return PASS; }
		}
		if (!fin[i]) { say("=> %d MHz doesn't get stable\n", ladder[i]); break; }
	}
	return PASS;
}

static void crash_story(void)                      // after a freeze: what the frozen kernel said last
{
	char *b, *p; int n, i; unsigned off = 0;
	if (mock) return;
	b = malloc(4 << 20); if (!b) return;
	if ((n = get("/proc/pl_lk", b, 4 << 20)) > 0) {
		for (i = 0; i < n; i++) if (!b[i]) b[i] = ' ';
		if ((p = strstr(b, "POFFSTS[0xC]=0x"))) off = strtoul(p + 13, NULL, 16);
		if (off) say("The power chip says about the last restart: %s (%x)\n", off & 0x400 ? "watchdog, so the phone had frozen" : off & 2 ? "a supply failed" : off & 4 ? "a supply was overloaded" : off & 8 ? "too hot" : "normal", off);
	}
	free(b);
}

static int run(int more)
{
	int i, r, fin[NL] = { 0 };
	if (look()) { say("The kernel part isn't there, nothing was changed.\nDONE\n"); return 1; }
	if (batt() < 30) { say("The battery is at %d%%, charge it to 30%% or more first.\nDONE\n", batt()); return 1; }
	if (hung[0] && !strcmp(hung, boot)) { say("The GPU hung since the phone was started, so it needs a fresh start first: adb reboot. Then the same command again.\nDONE\n"); return 1; }
	if (more) {
		say("Going on with the last run. The phone went down %d time%s so far. Last test: %s\n", crashes, crashes == 1 ? "" : "s", what_was(&R[nr - 1]));
		if (R[nr - 1].r == DOWN) crash_story();
	} else say("Insomniac GPU lab 5, battery %d%%, GPU %d C, CPU %d C\n", batt(), st.tg, st.tb);
	if (worker_up()) { say("The GPU test doesn't start: %s\nNothing was changed.\nDONE\n", sh->why); return 1; }
	put(POLICY, "always_on");                     // the GPU's power stays on: switching it off after a hang could freeze the phone
	if (stock_speed()) { say("Stock speed doesn't run clean, stopping. %s\nDONE\n", st.fail); worker_down(); fix(0, 0); put(POLICY, "coarse_demand"); return 1; }

	say("\n## 1. The supply alone: the GPU stays at 770 MHz, only the voltage goes up from its normal %.2f mV\n", base_uv / 1000.0);
	r = supply_to(943750);
	if (!r) {
		fast = 0;
		say("Once more with the RAM at 1600 instead of 1866:\n");
		r = supply_to(943750);
		if (r == 1) say("=> With the slower RAM the supply can go up, so the RAM is what holds it back.\n");
		else if (!r) {
			fast = can[1] >= can[0];
			say("=> The supply only goes up to %.2f mV with the RAM at 1866 and to %.2f mV at 1600.\n", (can[1] ? can[1] : base_uv) / 1000.0, (can[0] ? can[0] : base_uv) / 1000.0);
			r = can[fast] > 0;
		}
	} else if (r > 0) say("=> The supply can go up, the RAM doesn't mind.\n");

	if (r > 0) {
		say("\n## 2. How far a voltage carries\n");
		r = climb();
		say("\n## 3. Every step with %.0f mV on top, longer, and with real speed changes\n", MARGIN / 1000.0);
		if (r != QUIT) r = finals(fin);
		for (i = NL - 1; r != QUIT && i >= 0; i--) if (fin[i]) { say("Half a minute at the top: "); r = step('K', ladder[i] * 1000, fin[i], mock ? 0.4 : 30, 0); break; }
	} else if (!r) for (i = 0; i < NL; i++) if (ladder[i] <= 1100) fin[i] = base_uv;
	worker_down();
	fix(0, 0);
	if (!hung[0] || strcmp(hung, boot)) put(POLICY, "coarse_demand");
	look();
	if (atomic_load(&sh->quit)) { say("Stopped by hand, everything is back to stock.\nDONE\n"); return 0; }
	if (r < 0) { say("\nThe supply part didn't get to its end, so there is no table this time.\nKernel part:\n%s", st.raw); return 2; }
	say("\n## Result (RAM at %d)\n%s", fast ? 1866 : 1600, ne ? "Measured edges:" : "");
	for (i = 0; i < ne; i++) say(" %.2f mV %d MHz%s", edge[i].uv / 1000.0, edge[i].khz / 1000, i == ne - 1 ? "\n" : ",");
	for (i = 0; i < NL; i++) if (fin[i]) say("%4d MHz  %7.2f mV\n", ladder[i], fin[i] / 1000.0);
	if (!mock) say("Kernel part:\n%s", st.raw);
	note("END\n");
	return 2;
}

static void sh_(const char *c)
{
	pid_t p; int s;
	if (mock) return;
	p = fork();
	if (!p) { setenv("PATH", "/sbin:/system/bin:/system/xbin:/vendor/bin", 1); execl("/system/bin/sh", "sh", "-c", c, (char *)NULL); _exit(127); }
	if (p > 0) waitpid(p, &s, 0);
}

static void after(void)                            // runs once at the first start after a freeze
{
	sh_("{ cat /proc/last_kmsg; echo PLLK; cat /proc/pl_lk; } > " CRASH " 2>/dev/null; chmod 644 " CRASH "; rm -f " AFTER);
	offmode(1);
}

static void bye(int s) { (void)s; atomic_store(&sh->quit, 1); }

static void watch(void)
{
	char b[4096]; int fd, n, idle = 0;
	while ((fd = open(REPORT, O_RDONLY)) < 0) ms(200);
	for (;;) {
		n = read(fd, b, sizeof b - 1);
		if (n > 0) { b[n] = 0; fputs(b, stdout); fflush(stdout); idle = 0; if (strstr(b, "DONE\n") || strstr(b, "RESTART\n")) break; }
		else { ms(300); if (++idle > 600) break; }
	}
	close(fd);
}

static int older(void)                             // pid of a run that is still going
{
	char b[64], l[256]; int pid = 0;
	if (get(PIDF, b, sizeof b) > 0) pid = atoi(b);
	if (pid <= 0) return 0;
	snprintf(b, sizeof b, "/proc/%d/cmdline", pid);
	return get(b, l, sizeof l) > 0 && strstr(l, "gpulab") ? pid : 0;
}

int main(int argc, char **argv)
{
	const char *what = argc > 1 ? argv[1] : "start"; int more, pid, i; pid_t p; struct sigaction sa = { 0 };
	mock = getenv("LAB_MOCK") != NULL;
	if (mock && getenv("LAB_LIGHT")) nkinds = SCENE;
	setvbuf(stdout, NULL, _IONBF, 0);
	sh = mmap(NULL, sizeof *sh, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0);
	if (sh == MAP_FAILED) return 1;
	if (!mock && geteuid()) { puts("Run me with su."); return 1; }
	if (!strcmp(what, "watch")) { watch(); return 0; }
	if (!mock && (pid = older())) {
		kill(pid, SIGTERM);
		for (i = 0; i < 60 && older(); i++) ms(500);
		if (older()) { kill(pid, SIGKILL); ms(500); }
	}
	if (!strcmp(what, "after")) { after(); return 0; }
	if (!strcmp(what, "stop")) { sh_("sleep 1; [ -d " SYS " ] && { echo 0 > " SYS "/fix; rmmod q63gpu; }; echo coarse_demand > " POLICY); if (offmode(1)) puts("(The bootloader setting off-mode-charge is still 0.)"); sh_("rm -f " AFTER); puts("Stopped, everything is back to stock."); return 0; }
	if (strcmp(what, "start") && strcmp(what, "fresh")) { puts("start, fresh (forget older results), watch or stop"); return 1; }
	sh_("mkdir -p " HOME "; cat " REPORT " >> " DIR "/insomniac_gpulab_old.txt 2>/dev/null; rm -f " REPORT "; [ -d " SYS " ] && { echo 0 > " SYS "/fix; rmmod q63gpu; }; insmod " DIR "/q63gpu5.ko");
	if (!mock && access(SYS "/fix", F_OK)) { puts("The kernel part (q63gpu5.ko) doesn't load, nothing was changed. Send me: dmesg | tail -n 20"); return 1; }
	if (!strcmp(what, "fresh")) { unlink(state_file()); unlink(KMSG); }
	more = load();
	if (!more) { unlink(state_file()); nr = crashes = 0; }
	if (!mock) {
		p = fork();
		if (p) { watch(); return 0; }
		setsid();
		rep = fopen(REPORT, "a"); if (rep) chmod(REPORT, 0644);
		i = open("/dev/null", O_RDWR); dup2(i, 0); dup2(i, 1); dup2(i, 2);
		{ FILE *f = fopen(PIDF, "w"); char b[16]; if (f) { fprintf(f, "%d\n", getpid()); fclose(f); } snprintf(b, sizeof b, "%d", getpid()); put("/dev/cpuset/tasks", b); }
		put("/sys/power/wake_lock", "insomniac_gpulab");
		say("The screen goes dark while the test runs, it takes about 5 minutes. If the phone freezes, it comes back by itself.\n");
		sh_("input keyevent 223");         // screen off: nothing else may use the GPU
		if (!fork()) recorder();
		sh_("mkdir -p /data/adb/service.d; cp " DIR "/gpulab5 " HOME "/gpulab5; chmod 755 " HOME "/gpulab5; printf '#!/system/bin/sh\\n" HOME "/gpulab5 after\\n' > " AFTER "; chmod 755 " AFTER "; sync");
		if (access(AFTER, X_OK) || offmode(0)) say("(The bootloader setting can't be changed: after a freeze the phone will sit in charging mode, start it by hand.)\n");
	}
	sa.sa_handler = bye; sigaction(SIGINT, &sa, NULL); sigaction(SIGTERM, &sa, NULL);
	signal(SIGHUP, SIG_IGN); signal(SIGPIPE, SIG_IGN);
	i = run(more);
	fix(0, 0);
	if (!mock) { put("/sys/power/wake_unlock", "insomniac_gpulab"); unlink(PIDF); }
	if (!mock) { if (offmode(1)) say("(The bootloader's off-mode-charge setting is still 0.)\n"); else sh_("rm -f " AFTER); }
	if (i == 2) {
		if (hung[0] && !strcmp(hung, boot)) { say("The GPU hung during this test, so the phone restarts itself once more to be clean.\nDONE\n"); if (!mock) { ms(2500); sync(); reboot(RB_AUTOBOOT); } }
		else say("DONE\n");
		i = 0;
	}
	return i;
}
