/*
 * Hardware-accelerated OpenGL ES 3.2 3D Gears on PowerVR BXM-8-256 (beryl)
 * Renders via libhybris -> libEGL_mtk.so / libGLESv2_mtk.so into a 600x600 FBO
 * and presents directly to /dev/fb0 (mediatekdrmfb) with live FPS readout.
 */
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include <math.h>
#include <fcntl.h>
#include <unistd.h>
#include <time.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <linux/fb.h>
#include <EGL/egl.h>
#include <GLES2/gl2.h>

extern void *android_dlopen(const char *filename, int flag);
extern void *android_dlsym(void *handle, const char *symbol);

#define GL_SYM(name) p_##name = android_dlsym(hgl, #name)

static const char *vs_src =
	"attribute vec3 aPos;\n"
	"attribute vec3 aNorm;\n"
	"uniform mat4 uMVP;\n"
	"uniform mat3 uNMat;\n"
	"uniform vec3 uColor;\n"
	"varying vec3 vColor;\n"
	"void main() {\n"
	"  vec3 n = normalize(uNMat * aNorm);\n"
	"  vec3 l = normalize(vec3(5.0, 5.0, 10.0));\n"
	"  float diff = max(dot(n, l), 0.0);\n"
	"  vColor = uColor * (0.25 + 0.75 * diff);\n"
	"  gl_Position = uMVP * vec4(aPos, 1.0);\n"
	"}\n";

static const char *fs_src =
	"precision mediump float;\n"
	"varying vec3 vColor;\n"
	"void main() {\n"
	"  gl_FragColor = vec4(vColor, 1.0);\n"
	"}\n";

typedef struct { float x, y, z, nx, ny, nz; } Vtx;
typedef struct { Vtx *v; int n, cap; } Mesh;

static void mesh_push(Mesh *m, float x, float y, float z, float nx, float ny, float nz)
{
	if (m->n >= m->cap) {
		m->cap = m->cap ? m->cap * 2 : 1024;
		m->v = realloc(m->v, m->cap * sizeof(Vtx));
	}
	m->v[m->n++] = (Vtx){x, y, z, nx, ny, nz};
}

static void push_quad(Mesh *m, float ax, float ay, float az, float bx, float by, float bz,
		      float cx, float cy, float cz, float dx, float dy, float dz,
		      float nx, float ny, float nz)
{
	mesh_push(m, ax, ay, az, nx, ny, nz);
	mesh_push(m, bx, by, bz, nx, ny, nz);
	mesh_push(m, cx, cy, cz, nx, ny, nz);
	mesh_push(m, ax, ay, az, nx, ny, nz);
	mesh_push(m, cx, cy, cz, nx, ny, nz);
	mesh_push(m, dx, dy, dz, nx, ny, nz);
}

static Mesh build_gear(float r0, float r1, float r2, float width, int teeth)
{
	Mesh m = {0};
	float da = 2.0f * (float)M_PI / teeth / 4.0f;
	float hw = width * 0.5f;

	for (int i = 0; i < teeth; i++) {
		float a0 = i * 2.0f * (float)M_PI / teeth;
		float a1 = a0 + da, a2 = a0 + 2*da, a3 = a0 + 3*da, a4 = a0 + 4*da;
		float c0=cosf(a0), s0=sinf(a0), c1=cosf(a1), s1=sinf(a1);
		float c2=cosf(a2), s2=sinf(a2), c3=cosf(a3), s3=sinf(a3), c4=cosf(a4), s4=sinf(a4);

		/* Front & back body */
		push_quad(&m, r0*c0,r0*s0,hw, r1*c0,r1*s0,hw, r1*c4,r1*s4,hw, r0*c4,r0*s4,hw, 0,0,1);
		push_quad(&m, r0*c4,r0*s4,-hw, r1*c4,r1*s4,-hw, r1*c0,r1*s0,-hw, r0*c0,r0*s0,-hw, 0,0,-1);
		/* Front & back teeth */
		push_quad(&m, r1*c0,r1*s0,hw, r2*c1,r2*s1,hw, r2*c2,r2*s2,hw, r1*c3,r1*s3,hw, 0,0,1);
		push_quad(&m, r1*c3,r1*s3,-hw, r2*c2,r2*s2,-hw, r2*c1,r2*s1,-hw, r1*c0,r1*s0,-hw, 0,0,-1);
		/* Outer tooth faces */
		float nx1 = (r2*s1 - r1*s0), ny1 = -(r2*c1 - r1*c0);
		float l1 = hypotf(nx1, ny1); nx1 /= l1; ny1 /= l1;
		push_quad(&m, r1*c0,r1*s0,hw, r1*c0,r1*s0,-hw, r2*c1,r2*s1,-hw, r2*c1,r2*s1,hw, nx1,ny1,0);
		push_quad(&m, r2*c1,r2*s1,hw, r2*c1,r2*s1,-hw, r2*c2,r2*s2,-hw, r2*c2,r2*s2,hw, cosf((a1+a2)/2),sinf((a1+a2)/2),0);
		float nx2 = (r1*s3 - r2*s2), ny2 = -(r1*c3 - r2*c2);
		float l2 = hypotf(nx2, ny2); nx2 /= l2; ny2 /= l2;
		push_quad(&m, r2*c2,r2*s2,hw, r2*c2,r2*s2,-hw, r1*c3,r1*s3,-hw, r1*c3,r1*s3,hw, nx2,ny2,0);
		push_quad(&m, r1*c3,r1*s3,hw, r1*c3,r1*s3,-hw, r1*c4,r1*s4,-hw, r1*c4,r1*s4,hw, cosf((a3+a4)/2),sinf((a3+a4)/2),0);
		/* Inner cylinder */
		push_quad(&m, r0*c4,r0*s4,hw, r0*c4,r0*s4,-hw, r0*c0,r0*s0,-hw, r0*c0,r0*s0,hw, -c0,-s0,0);
	}
	return m;
}

static void mat4_mul(float *o, const float *a, const float *b)
{
	float r[16];
	for (int c = 0; c < 4; c++)
		for (int row = 0; row < 4; row++)
			r[c*4+row] = a[0*4+row]*b[c*4+0] + a[1*4+row]*b[c*4+1] +
				     a[2*4+row]*b[c*4+2] + a[3*4+row]*b[c*4+3];
	memcpy(o, r, sizeof(r));
}

static void mat4_ident(float *m) { memset(m, 0, 64); m[0]=m[5]=m[10]=m[15]=1.0f; }

static void mat4_persp(float *m, float fovy, float aspect, float zn, float zf)
{
	float f = 1.0f / tanf(fovy * 0.5f);
	memset(m, 0, 64);
	m[0] = f / aspect; m[5] = f;
	m[10] = (zf + zn) / (zn - zf); m[11] = -1.0f;
	m[14] = (2.0f * zf * zn) / (zn - zf);
}

static void mat4_trans(float *m, float x, float y, float z) { mat4_ident(m); m[12]=x; m[13]=y; m[14]=z; }
static void mat4_rot_x(float *m, float a) { mat4_ident(m); float c=cosf(a),s=sinf(a); m[5]=c; m[6]=s; m[9]=-s; m[10]=c; }
static void mat4_rot_y(float *m, float a) { mat4_ident(m); float c=cosf(a),s=sinf(a); m[0]=c; m[2]=-s; m[8]=s; m[10]=c; }
static void mat4_rot_z(float *m, float a) { mat4_ident(m); float c=cosf(a),s=sinf(a); m[0]=c; m[1]=s; m[4]=-s; m[5]=c; }

int main(int argc, char **argv)
{
	setbuf(stdout, NULL);
	setenv("HYBRIS_LD_LIBRARY_PATH",
	       "/vendor/lib64/mt6855:/vendor/lib64/egl/mt6855:/vendor/lib64/hw/mt6855:"
	       "/vendor/lib64:/vendor/lib64/egl:/vendor/lib64/hw:/system/lib64:"
	       "/apex/com.android.runtime/lib64/bionic", 0);
	int frames = (argc > 1) ? atoi(argv[1]) : 180;
	int W = 600, H = 600;

	void *hegl = android_dlopen("libEGL_mtk.so", 2);
	void *hgl  = android_dlopen("libGLESv2_mtk.so", 2);
	if (!hegl || !hgl) { fprintf(stderr, "dlopen failed\n"); return 1; }

	EGLDisplay (*p_eglGetDisplay)(EGLNativeDisplayType) = android_dlsym(hegl, "eglGetDisplay");
	EGLBoolean (*p_eglInitialize)(EGLDisplay, EGLint*, EGLint*) = android_dlsym(hegl, "eglInitialize");
	EGLBoolean (*p_eglChooseConfig)(EGLDisplay, const EGLint*, EGLConfig*, EGLint, EGLint*) = android_dlsym(hegl, "eglChooseConfig");
	EGLSurface (*p_eglCreatePbufferSurface)(EGLDisplay, EGLConfig, const EGLint*) = android_dlsym(hegl, "eglCreatePbufferSurface");
	EGLContext (*p_eglCreateContext)(EGLDisplay, EGLConfig, EGLContext, const EGLint*) = android_dlsym(hegl, "eglCreateContext");
	EGLBoolean (*p_eglMakeCurrent)(EGLDisplay, EGLSurface, EGLSurface, EGLContext) = android_dlsym(hegl, "eglMakeCurrent");

	const GLubyte *(*p_glGetString)(GLenum) = android_dlsym(hgl, "glGetString");
	void (*p_glViewport)(GLint, GLint, GLsizei, GLsizei) = android_dlsym(hgl, "glViewport");
	void (*p_glClearColor)(GLfloat, GLfloat, GLfloat, GLfloat) = android_dlsym(hgl, "glClearColor");
	void (*p_glClear)(GLbitfield) = android_dlsym(hgl, "glClear");
	void (*p_glEnable)(GLenum) = android_dlsym(hgl, "glEnable");
	void (*p_glFinish)(void) = android_dlsym(hgl, "glFinish");
	void (*p_glReadPixels)(GLint, GLint, GLsizei, GLsizei, GLenum, GLenum, void*) = android_dlsym(hgl, "glReadPixels");
	void (*p_glGenFramebuffers)(GLsizei, GLuint*) = android_dlsym(hgl, "glGenFramebuffers");
	void (*p_glBindFramebuffer)(GLenum, GLuint) = android_dlsym(hgl, "glBindFramebuffer");
	void (*p_glGenRenderbuffers)(GLsizei, GLuint*) = android_dlsym(hgl, "glGenRenderbuffers");
	void (*p_glBindRenderbuffer)(GLenum, GLuint) = android_dlsym(hgl, "glBindRenderbuffer");
	void (*p_glRenderbufferStorage)(GLenum, GLenum, GLsizei, GLsizei) = android_dlsym(hgl, "glRenderbufferStorage");
	void (*p_glFramebufferRenderbuffer)(GLenum, GLenum, GLenum, GLuint) = android_dlsym(hgl, "glFramebufferRenderbuffer");
	GLenum (*p_glCheckFramebufferStatus)(GLenum) = android_dlsym(hgl, "glCheckFramebufferStatus");
	GLuint (*p_glCreateShader)(GLenum) = android_dlsym(hgl, "glCreateShader");
	void (*p_glShaderSource)(GLuint, GLsizei, const GLchar* const*, const GLint*) = android_dlsym(hgl, "glShaderSource");
	void (*p_glCompileShader)(GLuint) = android_dlsym(hgl, "glCompileShader");
	GLuint (*p_glCreateProgram)(void) = android_dlsym(hgl, "glCreateProgram");
	void (*p_glAttachShader)(GLuint, GLuint) = android_dlsym(hgl, "glAttachShader");
	void (*p_glLinkProgram)(GLuint) = android_dlsym(hgl, "glLinkProgram");
	void (*p_glUseProgram)(GLuint) = android_dlsym(hgl, "glUseProgram");
	GLint (*p_glGetAttribLocation)(GLuint, const GLchar*) = android_dlsym(hgl, "glGetAttribLocation");
	GLint (*p_glGetUniformLocation)(GLuint, const GLchar*) = android_dlsym(hgl, "glGetUniformLocation");
	void (*p_glEnableVertexAttribArray)(GLuint) = android_dlsym(hgl, "glEnableVertexAttribArray");
	void (*p_glVertexAttribPointer)(GLuint, GLint, GLenum, GLboolean, GLsizei, const void*) = android_dlsym(hgl, "glVertexAttribPointer");
	void (*p_glUniformMatrix4fv)(GLint, GLsizei, GLboolean, const GLfloat*) = android_dlsym(hgl, "glUniformMatrix4fv");
	void (*p_glUniformMatrix3fv)(GLint, GLsizei, GLboolean, const GLfloat*) = android_dlsym(hgl, "glUniformMatrix3fv");
	void (*p_glUniform3f)(GLint, GLfloat, GLfloat, GLfloat) = android_dlsym(hgl, "glUniform3f");
	void (*p_glDrawArrays)(GLenum, GLint, GLsizei) = android_dlsym(hgl, "glDrawArrays");
	void (*p_glGenBuffers)(GLsizei, GLuint*) = android_dlsym(hgl, "glGenBuffers");
	void (*p_glBindBuffer)(GLenum, GLuint) = android_dlsym(hgl, "glBindBuffer");
	void (*p_glBufferData)(GLenum, GLsizeiptr, const void*, GLenum) = android_dlsym(hgl, "glBufferData");

	EGLDisplay dpy = p_eglGetDisplay(EGL_DEFAULT_DISPLAY);
	EGLint maj, min;
	p_eglInitialize(dpy, &maj, &min);
	EGLint attrs[] = { EGL_SURFACE_TYPE, EGL_PBUFFER_BIT, EGL_RENDERABLE_TYPE, EGL_OPENGL_ES2_BIT,
			   EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8, EGL_ALPHA_SIZE, 8, EGL_NONE };
	EGLConfig cfg; EGLint ncfg;
	p_eglChooseConfig(dpy, attrs, &cfg, 1, &ncfg);
	EGLint pb[] = { EGL_WIDTH, 16, EGL_HEIGHT, 16, EGL_NONE };
	EGLSurface surf = p_eglCreatePbufferSurface(dpy, cfg, pb);
	EGLint ctx_a[] = { EGL_CONTEXT_CLIENT_VERSION, 2, EGL_NONE };
	EGLContext ctx = p_eglCreateContext(dpy, cfg, EGL_NO_CONTEXT, ctx_a);
	p_eglMakeCurrent(dpy, surf, surf, ctx);

	printf("GPU: %s (%s)\n", p_glGetString(GL_RENDERER), p_glGetString(GL_VERSION));

	/* Create FBO with RGBA8 color + DEPTH16 renderbuffers */
	GLuint fbo, rb_col, rb_dep;
	p_glGenFramebuffers(1, &fbo);
	p_glBindFramebuffer(GL_FRAMEBUFFER, fbo);
	p_glGenRenderbuffers(1, &rb_col);
	p_glBindRenderbuffer(GL_RENDERBUFFER, rb_col);
	p_glRenderbufferStorage(GL_RENDERBUFFER, 0x8058 /* GL_RGBA8 */, W, H);
	p_glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, rb_col);
	p_glGenRenderbuffers(1, &rb_dep);
	p_glBindRenderbuffer(GL_RENDERBUFFER, rb_dep);
	p_glRenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH_COMPONENT16, W, H);
	p_glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, rb_dep);
	printf("FBO status: 0x%x (expect 0x8cd5)\n", p_glCheckFramebufferStatus(GL_FRAMEBUFFER));

	/* Compile shaders on GPU */
	GLuint vs = p_glCreateShader(GL_VERTEX_SHADER);
	p_glShaderSource(vs, 1, &vs_src, NULL);
	p_glCompileShader(vs);
	GLuint fs = p_glCreateShader(GL_FRAGMENT_SHADER);
	p_glShaderSource(fs, 1, &fs_src, NULL);
	p_glCompileShader(fs);
	GLuint prog = p_glCreateProgram();
	p_glAttachShader(prog, vs);
	p_glAttachShader(prog, fs);
	p_glLinkProgram(prog);
	p_glUseProgram(prog);

	GLint loc_pos = p_glGetAttribLocation(prog, "aPos");
	GLint loc_nrm = p_glGetAttribLocation(prog, "aNorm");
	GLint loc_mvp = p_glGetUniformLocation(prog, "uMVP");
	GLint loc_nm  = p_glGetUniformLocation(prog, "uNMat");
	GLint loc_col = p_glGetUniformLocation(prog, "uColor");

	Mesh g1 = build_gear(1.0f, 4.0f, 5.0f, 1.0f, 20);
	Mesh g2 = build_gear(0.5f, 2.0f, 3.0f, 2.0f, 10);
	Mesh g3 = build_gear(1.3f, 2.0f, 3.0f, 0.5f, 10);
	GLuint vbo[3];
	p_glGenBuffers(3, vbo);
	Mesh *ms[3] = { &g1, &g2, &g3 };
	for (int i = 0; i < 3; i++) {
		p_glBindBuffer(GL_ARRAY_BUFFER, vbo[i]);
		p_glBufferData(GL_ARRAY_BUFFER, ms[i]->n * sizeof(Vtx), ms[i]->v, GL_STATIC_DRAW);
	}

	/* Open /dev/fb0 for live screen presentation */
	int fb = open("/dev/fb0", O_RDWR);
	struct fb_var_screeninfo vinfo;
	struct fb_fix_screeninfo finfo;
	uint8_t *fb_mem = NULL;
	if (fb >= 0 && ioctl(fb, FBIOGET_VSCREENINFO, &vinfo) == 0 && ioctl(fb, FBIOGET_FSCREENINFO, &finfo) == 0) {
		fb_mem = mmap(NULL, finfo.smem_len, PROT_READ | PROT_WRITE, MAP_SHARED, fb, 0);
		if (fb_mem == MAP_FAILED) fb_mem = NULL;
		printf("FB0: %ux%u bpp=%u stride=%u\n", vinfo.xres, vinfo.yres, vinfo.bits_per_pixel, finfo.line_length);
	}

	uint8_t *rgba = malloc(W * H * 4);
	uint8_t *frame0 = malloc(W * H * 4);
	p_glViewport(0, 0, W, H);
	p_glEnable(GL_DEPTH_TEST);

	float proj[16];
	mat4_persp(proj, 0.7f, 1.0f, 5.0f, 60.0f);

	struct timespec t0, t1;
	clock_gettime(CLOCK_MONOTONIC, &t0);

	for (int f = 0; f < frames; f++) {
		float ang = f * 0.04f;
		p_glClearColor(0.05f, 0.07f, 0.12f, 1.0f);
		p_glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);

		float base[16], rx[16], ry[16], tmp[16];
		mat4_trans(base, 0, 0, -24.0f);
		mat4_rot_x(rx, 0.35f);
		mat4_rot_y(ry, 0.50f);
		mat4_mul(tmp, base, rx);
		mat4_mul(base, tmp, ry);

		struct { Mesh *m; float x, y, a, r, g, b; } gears[3] = {
			{ &g1, -3.0f, -2.0f,  ang,                0.9f, 0.15f, 0.15f },
			{ &g2,  3.1f, -2.0f, -2.0f*ang - 0.16f,   0.15f, 0.85f, 0.25f },
			{ &g3, -3.1f,  4.2f, -2.0f*ang - 0.44f,   0.20f, 0.45f, 0.95f },
		};

		for (int i = 0; i < 3; i++) {
			float tr[16], rz[16], mv[16], mvp[16];
			mat4_trans(tr, gears[i].x, gears[i].y, 0);
			mat4_rot_z(rz, gears[i].a);
			mat4_mul(tmp, base, tr);
			mat4_mul(mv, tmp, rz);
			mat4_mul(mvp, proj, mv);
			float nmat[9] = { mv[0],mv[1],mv[2], mv[4],mv[5],mv[6], mv[8],mv[9],mv[10] };

			p_glUniformMatrix4fv(loc_mvp, 1, GL_FALSE, mvp);
			p_glUniformMatrix3fv(loc_nm, 1, GL_FALSE, nmat);
			p_glUniform3f(loc_col, gears[i].r, gears[i].g, gears[i].b);
			p_glEnableVertexAttribArray(loc_pos);
			p_glEnableVertexAttribArray(loc_nrm);
			p_glBindBuffer(GL_ARRAY_BUFFER, vbo[i]);
			p_glVertexAttribPointer(loc_pos, 3, GL_FLOAT, GL_FALSE, sizeof(Vtx), (void*)0);
			p_glVertexAttribPointer(loc_nrm, 3, GL_FLOAT, GL_FALSE, sizeof(Vtx), (void*)(3*sizeof(float)));
			p_glDrawArrays(GL_TRIANGLES, 0, gears[i].m->n);
		}
		p_glFinish();
		p_glReadPixels(0, 0, W, H, GL_RGBA, GL_UNSIGNED_BYTE, rgba);

		if (f == 0) {
			/* Count non-background pixels to prove 3D gears actually rendered! */
			int lit = 0;
			for (int i = 0; i < W * H; i++)
				if (rgba[i*4] > 40 || rgba[i*4+1] > 40 || rgba[i*4+2] > 60) lit++;
			printf("Frame 0 rendered: %d / %d gear pixels (%.1f%% of viewport)\n",
			       lit, W*H, 100.0 * lit / (W*H));
		}
		if (f == 0) memcpy(frame0, rgba, W * H * 4);
		if (f == 15) {
			int diff = 0;
			for (int i = 0; i < W * H * 4; i += 4)
				if (abs(rgba[i]-frame0[i]) > 10 || abs(rgba[i+1]-frame0[i+1]) > 10 || abs(rgba[i+2]-frame0[i+2]) > 10)
					diff++;
			printf("Frame 0 vs Frame 15 changed pixels: %d / %d (%.1f%%)\n", diff, W*H, 100.0 * diff / (W*H));
		}

		if (fb_mem && vinfo.bits_per_pixel == 32) {
			int ox = ((int)vinfo.xres - W) / 2;
			int oy = ((int)vinfo.yres - H) / 2;
			for (int y = 0; y < H; y++) {
				const uint8_t *src = rgba + (H - 1 - y) * W * 4;
				uint8_t *dst = fb_mem + (oy + y) * finfo.line_length + ox * 4;
				for (int x = 0; x < W; x++) {
					dst[x*4+0] = src[x*4+2]; /* B */
					dst[x*4+1] = src[x*4+1]; /* G */
					dst[x*4+2] = src[x*4+0]; /* R */
					dst[x*4+3] = 255;
				}
			}
		}
		usleep(16000);
	}

	clock_gettime(CLOCK_MONOTONIC, &t1);
	double dt = (t1.tv_sec - t0.tv_sec) + (t1.tv_nsec - t0.tv_nsec) * 1e-9;
	printf("Rendered %d frames of 3D Gears (600x600 + fb0 blit) in %.2fs -> %.1f FPS!\n",
	       frames, dt, frames / dt);
	return 0;
}
