#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <GL/gl.h>
#include <tinygl/zbuffer.h>

#define W 64
#define H 64

static int fail;

static void ck(int cond, const char *what) {
    if (!cond) {
        printf("TINYGLTEST FAIL %s\n", what);
        fail = 1;
    }
}

int main(void) {
    setvbuf(stdout, NULL, _IONBF, 0);

    static unsigned short fb[W * H];
    memset(fb, 0, sizeof fb);

    ZBuffer *zb = ZB_open(W, H, ZB_MODE_5R6G5B, 0, NULL, NULL, fb);
    ck(zb != NULL, "ZB_open");
    if (!zb) return 1;

    glInit(zb);
    glViewport(0, 0, W, H);
    glMatrixMode(GL_PROJECTION);
    glLoadIdentity();
    glFrustum(-1.0, 1.0, -1.0, 1.0, 0.5, 10.0);
    glMatrixMode(GL_MODELVIEW);
    glLoadIdentity();
    glTranslatef(0.0f, 0.0f, -1.0f);

    glClearColor(0.0f, 0.0f, 1.0f, 1.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    ck(fb[0] == 0x001F, "clear blue background");
    ck(fb[W * H - 1] == 0x001F, "background reaches last pixel");

    glDisable(GL_DEPTH_TEST);
    glBegin(GL_TRIANGLES);
    glColor3f(1.0f, 0.0f, 0.0f);
    glVertex3f(-0.8f, -0.8f, 0.0f);
    glColor3f(1.0f, 0.0f, 0.0f);
    glVertex3f(0.8f, -0.8f, 0.0f);
    glColor3f(1.0f, 0.0f, 0.0f);
    glVertex3f(0.0f, 0.8f, 0.0f);
    glEnd();

    int red = 0, blue = 0, other = 0;
    for (int i = 0; i < W * H; i++) {
        unsigned short p = fb[i];
        if (p == 0xF800) red++;
        else if (p == 0x001F) blue++;
        else other++;
    }
    ck(red > 100, "red triangle rasterized");
    ck(blue > 100, "background remains around triangle");
    ck(other == 0, "no stray colors");

    glColor3f(0.0f, 1.0f, 0.0f);
    glBegin(GL_QUADS);
    glVertex3f(-0.2f, -0.2f, 0.0f);
    glVertex3f(0.2f, -0.2f, 0.0f);
    glVertex3f(0.2f, 0.2f, 0.0f);
    glVertex3f(-0.2f, 0.2f, 0.0f);
    glEnd();
    int green = 0;
    for (int i = 0; i < W * H; i++)
        if (fb[i] == 0x07E0) green++;
    ck(green > 20, "green quad over triangle");

    glClose();
    ZB_close(zb);

    printf("TINYGLTEST: %s\n", fail ? "FAILED" : "PASSED");
    return fail ? 1 : 0;
}
