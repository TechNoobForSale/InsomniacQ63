/* SPDX-License-Identifier: GPL-2.0 */
/* the GPU part of the InsomniacQ63 module */
struct kobject;
int q63_gpu_start(struct kobject *dir);		/* 0 = the GPU steps are there or will come */
void q63_gpu_tick(void);				/* some times per second, from the heat guard's thread */
void q63_gpu_heat(int steps);			/* hold back so many steps, from the heat guard's thread */
