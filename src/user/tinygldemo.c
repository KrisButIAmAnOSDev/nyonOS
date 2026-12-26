#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <sys/ioctl.h>
#include <GL/gl.h>
#include <tinygl/zbuffer.h>

struct fb_info {
    uint32_t xres, yres, xres_virtual, yres_virtual;
    uint32_t xoffset, yoffset, bpp, grayscale;
    uint8_t rsize, rsh, gsize, gsh, bsize, bsh, asize, ash;
};

struct fb_screen_create { uint32_t w, h; uint64_t phys, size; uint32_t id; };
struct fb_rect { uint32_t x, y, w, h; };
struct fb_present { uint32_t id; struct fb_rect rect; };

#define FB_GET_INFO   0x4600
#define FB_SCREEN_NEW 0x4680
#define FB_PRESENT    0x4681
#define FB_SCREEN_FREE 0x4683

#define EV_KEY 1
#define KEY_ESC 1
#define KEY_Q   16

struct key_event {
    uint64_t sec, nsec;
    uint16_t type, code;
    int32_t value;
};

static unsigned char tex[16 * 16 * 3];

static void make_texture(void) {
    static const unsigned char tint[4][3] = {
        {255, 90, 90}, {90, 255, 90}, {90, 90, 255}, {255, 255, 90},
    };
    for (int y = 0; y < 16; y++) {
        for (int x = 0; x < 16; x++) {
            int cell = ((x >> 2) ^ (y >> 2)) & 1;
            int quad = ((x >> 3) & 1) + ((y >> 3) & 1) * 2;
            int i = (y * 16 + x) * 3;
            for (int c = 0; c < 3; c++)
                tex[i + c] = cell ? tint[quad][c] : 30;
        }
    }
}

static void draw_cube(void) {
    static const float v[6][4][3] = {
        {{-1, -1,  1}, { 1, -1,  1}, { 1,  1,  1}, {-1,  1,  1}},
        {{ 1, -1, -1}, {-1, -1, -1}, {-1,  1, -1}, { 1,  1, -1}},
        {{-1, -1, -1}, {-1, -1,  1}, {-1,  1,  1}, {-1,  1, -1}},
        {{ 1, -1,  1}, { 1, -1, -1}, { 1,  1, -1}, { 1,  1,  1}},
        {{-1,  1,  1}, { 1,  1,  1}, { 1,  1, -1}, {-1,  1, -1}},
        {{-1, -1, -1}, { 1, -1, -1}, { 1, -1,  1}, {-1, -1,  1}},
    };
    static const float tc[4][2] = {{0, 0}, {1, 0}, {1, 1}, {0, 1}};

    glColor3f(1.0f, 1.0f, 1.0f);
    glBegin(GL_QUADS);
    for (int f = 0; f < 6; f++) {
        for (int i = 0; i < 4; i++) {
            glTexCoord2f(tc[i][0], tc[i][1]);
            glVertex3f(v[f][i][0], v[f][i][1], v[f][i][2]);
        }
    }
    glEnd();
}

static void blit(uint32_t *dst, const uint16_t *src, int n) {
    for (int i = 0; i < n; i++) {
        unsigned p = src[i];
        unsigned r = (p >> 11) & 0x1f;
        unsigned g = (p >> 5) & 0x3f;
        unsigned b = p & 0x1f;
        r = (r << 3) | (r >> 2);
        g = (g << 2) | (g >> 4);
        b = (b << 3) | (b >> 2);
        dst[i] = (r << 16) | (g << 8) | b;
    }
}

int main(int argc, char **argv) {
    int max_frames = -1;
    if (argc == 3 && !strcmp(argv[1], "-n")) max_frames = atoi(argv[2]);

    int fd = open("/DEV/FB0", O_RDWR);
    if (fd < 0) {
        printf("TINYGLDEMO: no /DEV/FB0\n");
        return 1;
    }

    struct fb_info info;
    memset(&info, 0, sizeof info);
    if (ioctl(fd, FB_GET_INFO, &info) != 0 || !info.xres || !info.yres) {
        printf("TINYGLDEMO: no framebuffer mode\n");
        close(fd);
        return 1;
    }

    int w = (int)info.xres;
    int h = (int)info.yres;
    if (w > 640) {
        h = (int)((long)h * 640 / w);
        w = 640;
    }
    h &= ~1;

    struct fb_screen_create sc;
    memset(&sc, 0, sizeof sc);
    sc.w = (uint32_t)w;
    sc.h = (uint32_t)h;
    if (ioctl(fd, FB_SCREEN_NEW, &sc) != 0 || !sc.phys) {
        printf("TINYGLDEMO: screen create failed (%dx%d)\n", w, h);
        close(fd);
        return 1;
    }

    uint32_t id = sc.id;
    if (ioctl(fd, 0x4682, &id) != 0) {
        printf("TINYGLDEMO: screen switch failed\n");
        ioctl(fd, FB_SCREEN_FREE, &id);
        close(fd);
        return 1;
    }

    uint32_t *screen = (uint32_t *)(uintptr_t)sc.phys;
    uint16_t *pix = (uint16_t *)malloc((size_t)w * (size_t)h * 2);
    if (!pix) {
        printf("TINYGLDEMO: out of memory\n");
        ioctl(fd, FB_SCREEN_FREE, &id);
        close(fd);
        return 1;
    }
    memset(pix, 0, (size_t)w * (size_t)h * 2);

    ZBuffer *zb = ZB_open(w, h, ZB_MODE_5R6G5B, 0, NULL, NULL, pix);
    if (!zb) {
        printf("TINYGLDEMO: ZB_open failed\n");
        free(pix);
        ioctl(fd, FB_SCREEN_FREE, &id);
        close(fd);
        return 1;
    }

    make_texture();
    glInit(zb);
    glViewport(0, 0, w, h);
    glEnable(GL_DEPTH_TEST);
    glEnable(GL_TEXTURE_2D);

    GLuint t;
    glGenTextures(1, &t);
    glBindTexture(GL_TEXTURE_2D, t);
    glTexImage2D(GL_TEXTURE_2D, 0, 3, 16, 16, 0, GL_RGB, GL_UNSIGNED_BYTE, tex);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_REPEAT);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_REPEAT);
    glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_DECAL);

    int evfd = open("/dev/input/event0", O_RDONLY | O_NONBLOCK);
    printf("TINYGLDEMO: %dx%d, press ESC to quit\n", w, h);
    fflush(stdout);

    int frames = 0;
    float ax = 20.0f, ay = 0.0f;
    for (;;) {
        if (evfd >= 0) {
            struct key_event evs[16];
            ssize_t n;
            while ((n = read(evfd, evs, sizeof evs)) > 0) {
                int cnt = (int)(n / (ssize_t)sizeof evs[0]);
                for (int i = 0; i < cnt; i++) {
                    if (evs[i].type == EV_KEY && evs[i].value == 1 &&
                        (evs[i].code == KEY_ESC || evs[i].code == KEY_Q))
                        goto done;
                }
            }
        }
        if (max_frames >= 0 && frames >= max_frames) break;

        glClearColor(0.04f, 0.06f, 0.12f, 1.0f);
        glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);

        glMatrixMode(GL_PROJECTION);
        glLoadIdentity();
        float aspect = (float)w / (float)h;
        glFrustum(-aspect, aspect, -1.0, 1.0, 2.5, 30.0);

        glMatrixMode(GL_MODELVIEW);
        glLoadIdentity();
        glTranslatef(0.0f, 0.0f, -8.0f);
        glRotatef(ax, 1.0f, 0.0f, 0.0f);
        glRotatef(ay, 0.0f, 1.0f, 0.0f);
        draw_cube();
        glRotatef(ay * 2.0f, 0.0f, 1.0f, 0.0f);
        glTranslatef(2.6f, 0.6f, 0.5f);
        glScalef(0.45f, 0.45f, 0.45f);
        draw_cube();

        blit(screen, pix, w * h);
        struct fb_present p;
        p.id = id;
        p.rect.x = 0;
        p.rect.y = 0;
        p.rect.w = (uint32_t)w;
        p.rect.h = (uint32_t)h;
        ioctl(fd, FB_PRESENT, &p);

        ax += 0.9f;
        ay += 1.3f;
        frames++;
        usleep(10000);
    }

done:
    if (evfd >= 0) close(evfd);
    glClose();
    ZB_close(zb);
    free(pix);
    ioctl(fd, FB_SCREEN_FREE, &id);
    close(fd);
    printf("TINYGLDEMO: done frames=%d\n", frames);
    return 0;
}
