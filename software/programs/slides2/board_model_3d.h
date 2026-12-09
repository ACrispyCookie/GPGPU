#ifndef SLIDES_BOARD_H
#define SLIDES_BOARD_H

/*
 * The 3D board, host side: the geometry of a frame. For a pose (deck.h) it
 * turns the boxes of slides_board_boxes, projects them and keeps the faces
 * that look at the viewer. Painter's order replaces a depth buffer, which
 * would double the GPU's DDR traffic: the boxes are convex and do not cross,
 * so the faces of one box never overlap, and the boxes go back to front:
 * those under the PCB, the PCB, then those on top, or the other way round
 * when the viewer looks at the bottom. Every face then fills its pixels in an
 * id map, and each row of the map becomes spans (slides2.h), with the texel at
 * both ends of a span exact for the perspective. slides_board (slides2.c)
 * draws the spans.
 *
 * Host only: included by host.c after slides_deck.h.
 */

#include <stdint.h>
#include <string.h>

#define BOARD_PI 3.14159265f
#define BOARD_DISTANCE 300.0f /* mm from the viewer to the centre of the PCB */
#define BOARD_LENGTH 86.14f   /* mm: the long side of the PCB, `size` pixels on the screen */
#define BOARD_FACES (SLIDES_BOARD_BOXES * 3)
#define BOARD_EMPTY 255

typedef struct {
    float x, y, z;
} vec3_t;

typedef struct {
    int x, y, size;
    float yaw, tilt, roll; /* degrees */
} board_look_t;

typedef struct {
    float sx[4], sy[4];  /* the corners on the screen */
    vec3_t origin, eu, ev; /* the face in view space: origin + a eu + b ev, a and b in 0..1 */
    float u0, u1, v0, v1;  /* texels at a, b = 0 and 1 (level 0) */
    int tex;               /* -1: flat */
    uint32_t color;        /* flat: the colour's offset in the assets */
    unsigned int shade;    /* 0..256 */
    int level;             /* mip level */
} board_face_t;

static struct {
    board_look_t look;     /* what faces[] was made for */
    int valid;
    float f;               /* pixels per mm at distance 1 */
    int count;
    board_face_t faces[BOARD_FACES];
    int x0, y0, x1, y1;    /* the screen box of all the corners */
    uint8_t id[SLIDES_HEIGHT][SLIDES_WIDTH];
    uint32_t rows[SLIDES_HEIGHT];
    uint32_t segs[SLIDES_SPANS_MAX * SLIDES_SPAN_WORDS];
} board;

/* ---- Small maths: the A9 program has no libm ---------------------------- */

static float board_sin(float degrees)
{
    /* to -180 .. 180, then a 7th-order odd polynomial on -90 .. 90 */
    float d = degrees - 360.0f * (float)(int)(degrees / 360.0f);
    if (d > 180.0f)
        d -= 360.0f;
    if (d < -180.0f)
        d += 360.0f;
    if (d > 90.0f)
        d = 180.0f - d;
    if (d < -90.0f)
        d = -180.0f - d;
    float x = d * (BOARD_PI / 180.0f), x2 = x * x;
    return x * (1.0f - x2 / 6.0f * (1.0f - x2 / 20.0f * (1.0f - x2 / 42.0f)));
}

static float board_cos(float degrees) { return board_sin(degrees + 90.0f); }

static int board_floor(float a)
{
    int i = (int)a;
    return (float)i > a ? i - 1 : i;
}

static int board_ceil(float a) { return -board_floor(-a); }

static vec3_t v3(float x, float y, float z)
{
    vec3_t v = {x, y, z};
    return v;
}

static vec3_t v_sub(vec3_t a, vec3_t b) { return v3(a.x - b.x, a.y - b.y, a.z - b.z); }
static float v_dot(vec3_t a, vec3_t b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
static vec3_t v_cross(vec3_t a, vec3_t b) { return v3(a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x); }

/* ---- The pose ------------------------------------------------------------ */

/* Model to view: yaw about y, tilt about x, roll about z; the viewer is at
 * the origin, looking down -z at the PCB's centre at z = -BOARD_DISTANCE. */
typedef struct {
    float m[3][3];
} board_rotation_t;

static board_rotation_t board_rotation(const board_look_t *l)
{
    float cy = board_cos(l->yaw), sy = board_sin(l->yaw);
    float ct = board_cos(l->tilt), st = board_sin(l->tilt);
    float cr = board_cos(l->roll), sr = board_sin(l->roll);
    /* Rx(tilt) * Ry(yaw) */
    float a[3][3] = {{cy, 0, sy}, {st * sy, ct, -st * cy}, {-ct * sy, st, ct * cy}};
    board_rotation_t r;
    for (int j = 0; j < 3; j++) {
        r.m[0][j] = cr * a[0][j] - sr * a[1][j];
        r.m[1][j] = sr * a[0][j] + cr * a[1][j];
        r.m[2][j] = a[2][j];
    }
    return r;
}

static vec3_t board_turn(const board_rotation_t *r, vec3_t v)
{
    return v3(r->m[0][0] * v.x + r->m[0][1] * v.y + r->m[0][2] * v.z,
              r->m[1][0] * v.x + r->m[1][1] * v.y + r->m[1][2] * v.z,
              r->m[2][0] * v.x + r->m[2][1] * v.y + r->m[2][2] * v.z);
}

static vec3_t board_view(const board_rotation_t *r, vec3_t v)
{
    vec3_t p = board_turn(r, v);
    p.z -= BOARD_DISTANCE;
    return p;
}

static void board_project(const board_look_t *l, vec3_t p, float *sx, float *sy)
{
    float k = board.f / -p.z;
    *sx = (float)l->x + p.x * k;
    *sy = (float)l->y - p.y * k;
}

/* The light, in view space: from the upper left, in front. */
static const vec3_t board_light = {-0.35f, 0.6f, 0.72f};

static unsigned int board_shade(vec3_t normal)
{
    float d = v_dot(normal, board_light);
    float s = 0.45f + 0.55f * (d > 0.0f ? d : 0.0f);
    return (unsigned int)(s * 256.0f);
}

/* Corner k (0..3, around the face) of face f of a box: x, y, z as 0 (lo) or 1 (hi). */
static vec3_t board_corner(const slides_box_t *b, int f, int k)
{
    int axis = f >> 1, side = f & 1;
    int a = axis == 0 ? 1 : 0, c = axis == 2 ? 1 : 2; /* the other two axes */
    int bits[3];
    bits[axis] = side;
    bits[a] = (k == 1) | (k == 2);
    bits[c] = k >> 1;
    return v3(bits[0] ? b->hi[0] : b->lo[0], bits[1] ? b->hi[1] : b->lo[1], bits[2] ? b->hi[2] : b->lo[2]);
}

static void board_add_box(const board_look_t *l, const board_rotation_t *r, const slides_box_t *b)
{
    for (int f = 0; f < 6; f++) {
        vec3_t n = v3(0, 0, 0);
        float sign = (f & 1) ? 1.0f : -1.0f;
        if (f >> 1 == 0)
            n.x = sign;
        else if (f >> 1 == 1)
            n.y = sign;
        else
            n.z = sign;
        vec3_t normal = board_turn(r, n);
        vec3_t p0 = board_view(r, board_corner(b, f, 0));
        if (v_dot(normal, p0) >= 0.0f) /* it faces away */
            continue;
        board_face_t *face = &board.faces[board.count++];
        for (int k = 0; k < 4; k++)
            board_project(l, board_view(r, board_corner(b, f, k)), &face->sx[k], &face->sy[k]);
        face->tex = b->tex[f];
        face->color = b->color[f];
        face->shade = board_shade(normal);
        face->level = 0;
        if (face->tex < 0)
            continue;
        /* x and z of the box map onto the texture */
        float y = (f & 1) ? b->hi[1] : b->lo[1];
        face->origin = board_view(r, v3(b->lo[0], y, b->lo[2]));
        face->eu = v_sub(board_view(r, v3(b->hi[0], y, b->lo[2])), face->origin);
        face->ev = v_sub(board_view(r, v3(b->lo[0], y, b->hi[2])), face->origin);
        const slides_texture_t *t = &slides_board_textures[face->tex][0];
        float tw = (float)t->width / (slides_board_rect[1] - slides_board_rect[0]);
        float th = (float)t->height / (slides_board_rect[3] - slides_board_rect[2]);
        face->u0 = (b->lo[0] - slides_board_rect[0]) * tw;
        face->u1 = (b->hi[0] - slides_board_rect[0]) * tw;
        face->v0 = (b->lo[2] - slides_board_rect[2]) * th;
        face->v1 = (b->hi[2] - slides_board_rect[2]) * th;

        /* the mip level: texels per pixel, from the face's area on the screen */
        float area = 0.0f;
        for (int k = 0; k < 4; k++) {
            int j = (k + 1) & 3;
            area += face->sx[k] * face->sy[j] - face->sx[j] * face->sy[k];
        }
        area = (area < 0.0f ? -area : area) * 0.5f;
        float texels = (face->u1 - face->u0) * (face->v1 - face->v0);
        while (face->level + 1 < SLIDES_BOARD_LEVELS && texels > area * 1.4f) {
            texels /= 4.0f;
            face->level++;
        }
    }
}

/* Depth of a box's centre, for the painter: larger is farther. */
static float board_depth(const board_rotation_t *r, const slides_box_t *b)
{
    vec3_t c = board_view(r, v3((b->lo[0] + b->hi[0]) / 2, (b->lo[1] + b->hi[1]) / 2, (b->lo[2] + b->hi[2]) / 2));
    return -c.z;
}

/* The faces of a look, in painter's order, and its box on the screen. */
static void board_build(const board_look_t *l)
{
    if (board.valid && memcmp(&board.look, l, sizeof *l) == 0)
        return;
    board.look = *l;
    board.valid = 1;
    board.count = 0;
    board.f = (float)l->size * BOARD_DISTANCE / BOARD_LENGTH;
    board_rotation_t r = board_rotation(l);

    /* The box on the screen: every corner */
    float x0 = 1e9f, y0 = 1e9f, x1 = -1e9f, y1 = -1e9f;
    for (int i = 0; i < SLIDES_BOARD_BOXES; i++)
        for (int k = 0; k < 8; k++) {
            const slides_box_t *b = &slides_board_boxes[i];
            float sx, sy;
            board_project(l, board_view(&r, v3((k & 1) ? b->hi[0] : b->lo[0], (k & 2) ? b->hi[1] : b->lo[1],
                                               (k & 4) ? b->hi[2] : b->lo[2])), &sx, &sy);
            x0 = sx < x0 ? sx : x0, x1 = sx > x1 ? sx : x1;
            y0 = sy < y0 ? sy : y0, y1 = sy > y1 ? sy : y1;
        }
    board.x0 = board_floor(x0) - 1, board.y0 = board_floor(y0) - 1;
    board.x1 = board_ceil(x1) + 1, board.y1 = board_ceil(y1) + 1;

    /* Box 0 is the PCB: does the viewer see its top? */
    const slides_box_t *pcb = &slides_board_boxes[0];
    vec3_t up = board_turn(&r, v3(0, 1, 0));
    int top = v_dot(up, board_view(&r, v3(0, pcb->hi[1], 0))) < 0.0f;

    /* Back to front: the far side's boxes, the PCB, then the near side's */
    int order[SLIDES_BOARD_BOXES], n = 0;
    float depth[SLIDES_BOARD_BOXES];
    for (int pass = 0; pass < 2; pass++) {
        int first = n;
        for (int i = 1; i < SLIDES_BOARD_BOXES; i++) {
            const slides_box_t *b = &slides_board_boxes[i];
            int above = b->lo[1] >= pcb->hi[1] - 0.01f;
            if (above != (pass == 0 ? !top : top))
                continue;
            depth[n] = board_depth(&r, b);
            order[n++] = i;
            for (int j = n - 1; j > first && depth[j] > depth[j - 1]; j--) {
                float d = depth[j];
                depth[j] = depth[j - 1], depth[j - 1] = d;
                int o = order[j];
                order[j] = order[j - 1], order[j - 1] = o;
            }
        }
        if (pass == 0)
            order[n++] = 0;
    }
    for (int i = 0; i < n; i++)
        board_add_box(l, &r, &slides_board_boxes[order[i]]);
}

/* The texel (at level 0) under the centre of pixel (px, py) of a face. */
static void board_texel(const board_face_t *face, float px, float py, float *u, float *v)
{
    /* The ray d through the pixel meets origin + a eu + b ev: solve [eu ev -d] (a b t) = -origin */
    vec3_t d = v3((px - (float)board.look.x) / board.f, -(py - (float)board.look.y) / board.f, -1.0f);
    vec3_t nd = v3(-d.x, -d.y, -d.z);
    vec3_t o = v3(-face->origin.x, -face->origin.y, -face->origin.z);
    float det = v_dot(face->eu, v_cross(face->ev, nd));
    float a = 0.0f, b = 0.0f;
    if (det != 0.0f) {
        a = v_dot(o, v_cross(face->ev, nd)) / det;
        b = v_dot(face->eu, v_cross(o, nd)) / det;
    }
    a = a < 0.0f ? 0.0f : a > 1.0f ? 1.0f : a;
    b = b < 0.0f ? 0.0f : b > 1.0f ? 1.0f : b;
    *u = face->u0 + a * (face->u1 - face->u0);
    *v = face->v0 + b * (face->v1 - face->v0);
}

/* One span of a face into words w (slides2.h) */
static void board_span(const board_face_t *face, int y, int x0, int x1, uint32_t *w)
{
    w[0] = (uint32_t)x0 | (uint32_t)x1 << 16;
    w[3] = w[4] = 0;
    if (face->tex < 0) {
        w[1] = w[2] = 0;
        w[5] = face->color;
        w[6] = 1u | face->shade << 16;
        return;
    }
    const slides_texture_t *t = &slides_board_textures[face->tex][face->level];
    const slides_texture_t *t0 = &slides_board_textures[face->tex][0];
    float su = (float)t->width / (float)t0->width, sv = (float)t->height / (float)t0->height;
    float ua, va, ub, vb;
    board_texel(face, (float)x0 + 0.5f, (float)y + 0.5f, &ua, &va);
    board_texel(face, (float)x1 - 0.5f, (float)y + 0.5f, &ub, &vb);
    /* in the level, inside it: the steps in between stay inside too */
    float umax = (float)t->width - 0.01f, vmax = (float)t->height - 0.01f;
    ua *= su, ub *= su, va *= sv, vb *= sv;
    ua = ua < 0 ? 0 : ua > umax ? umax : ua;
    ub = ub < 0 ? 0 : ub > umax ? umax : ub;
    va = va < 0 ? 0 : va > vmax ? vmax : va;
    vb = vb < 0 ? 0 : vb > vmax ? vmax : vb;
    int n = x1 - x0 - 1;
    w[1] = (uint32_t)(int32_t)(ua * 65536.0f);
    w[2] = (uint32_t)(int32_t)(va * 65536.0f);
    if (n > 0) {
        w[3] = (uint32_t)(int32_t)((ub - ua) * 65536.0f / (float)n);
        w[4] = (uint32_t)(int32_t)((vb - va) * 65536.0f / (float)n);
    }
    w[5] = t->data;
    w[6] = t->width | face->shade << 16;
}

/*
 * The spans of the look inside the rectangle cx0 <= x < cx1, cy0 <= y < cy1
 * (on the screen): board.rows[0 .. rows) and board.segs. Returns the words
 * of board.segs in use.
 */
static uint32_t board_spans(const board_look_t *l, int cx0, int cy0, int cx1, int cy1)
{
    board_build(l);
    for (int y = cy0; y < cy1; y++)
        memset(&board.id[y][cx0], BOARD_EMPTY, (size_t)(cx1 - cx0));
    for (int i = 0; i < board.count; i++) {
        const board_face_t *face = &board.faces[i];
        float ymin = face->sy[0], ymax = face->sy[0];
        for (int k = 1; k < 4; k++) {
            ymin = face->sy[k] < ymin ? face->sy[k] : ymin;
            ymax = face->sy[k] > ymax ? face->sy[k] : ymax;
        }
        int ya = board_ceil(ymin - 0.5f), yb = board_ceil(ymax - 0.5f);
        ya = ya < cy0 ? cy0 : ya;
        yb = yb > cy1 ? cy1 : yb;
        for (int y = ya; y < yb; y++) {
            float yc = (float)y + 0.5f, xl = 1e9f, xr = -1e9f;
            for (int k = 0; k < 4; k++) {
                int j = (k + 1) & 3;
                float ay = face->sy[k], by = face->sy[j];
                if ((ay <= yc && yc < by) || (by <= yc && yc < ay)) {
                    float x = face->sx[k] + (yc - ay) * (face->sx[j] - face->sx[k]) / (by - ay);
                    xl = x < xl ? x : xl;
                    xr = x > xr ? x : xr;
                }
            }
            if (xl > xr)
                continue;
            int xa = board_ceil(xl - 0.5f), xb = board_ceil(xr - 0.5f);
            xa = xa < cx0 ? cx0 : xa;
            xb = xb > cx1 ? cx1 : xb;
            if (xa < xb)
                memset(&board.id[y][xa], i, (size_t)(xb - xa));
        }
    }

    uint32_t used = 0;
    for (int y = cy0; y < cy1; y++) {
        uint32_t first = used / SLIDES_SPAN_WORDS, n = 0;
        const uint8_t *row = board.id[y];
        for (int x = cx0; x < cx1;) {
            int id = row[x], start = x;
            while (x < cx1 && row[x] == id)
                x++;
            if (id == BOARD_EMPTY || n == SLIDES_ROW_SPANS)
                continue;
            board_span(&board.faces[id], y, start, x, &board.segs[used]);
            used += SLIDES_SPAN_WORDS;
            n++;
        }
        board.rows[y - cy0] = first | n << 20;
    }
    return used;
}

#endif /* SLIDES_BOARD_H */
