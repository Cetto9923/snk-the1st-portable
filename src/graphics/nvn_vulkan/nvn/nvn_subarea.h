// Rectangular helpers for shrinking a render pass to the sub-rectangle its draws actually touch.
//
// 第二档渲染（720p 视口落在 1600x900 目标里）的每个后处理 pass 都只画原点对齐的 1280x720 子矩形，
// 但附件是整张 1600x900：加载、回写和清屏都按整张面积算，36% 的带宽和分块白做功。
// 这些纯函数判定“本 pass 是否只碰一个子矩形”，以及“后续绘制是否仍在里面”，由调用方决定是否收缩
// VkRenderPassBeginInfo.renderArea、以及在越界时退回整张面积。
// Pure functions: no Vulkan headers, so tests/graphics can compile them directly.
#pragma once

// (bx,by,bw,bh) 是否完全落在 (ax,ay,aw,ah) 内。空矩形不被任何矩形包含。
static inline int nvn_rect_contains(int ax, int ay, int aw, int ah, int bx, int by, int bw, int bh) {
    if (aw <= 0 || ah <= 0 || bw <= 0 || bh <= 0) return 0;
    return bx >= ax && by >= ay && bx + bw <= ax + aw && by + bh <= ay + ah;
}

// 视口 ∩ 剪裁区，向外取整到像素，并夹到附件内；结果写入 out[4] = {x,y,w,h}。空则返回 0。
// 视口高度可能为负（y 翻转），按上下边取整、再交换。
static inline int nvn_draw_bounds(const float vp[4], const int sc[4], long W, long H, int out[4]) {
    if (W <= 0 || H <= 0) return 0;
    double vx0 = vp[0], vy0 = vp[1], vx1 = vp[0] + (double)vp[2], vy1 = vp[1] + (double)vp[3];
    if (vy1 < vy0) { double t = vy0; vy0 = vy1; vy1 = t; }
    if (vx1 < vx0) { double t = vx0; vx0 = vx1; vx1 = t; }
    // 剪裁区是整数，但允许负偏移（NVN 用负偏移表示整屏外的部分）。
    double sx0 = sc[0], sy0 = sc[1], sx1 = (double)sc[0] + sc[2], sy1 = (double)sc[1] + sc[3];
    double x0 = vx0 > sx0 ? vx0 : sx0, y0 = vy0 > sy0 ? vy0 : sy0;
    double x1 = vx1 < sx1 ? vx1 : sx1, y1 = vy1 < sy1 ? vy1 : sy1;
    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    if (x1 > (double)W) x1 = (double)W;
    if (y1 > (double)H) y1 = (double)H;
    if (!(x1 > x0) || !(y1 > y0)) return 0;
    long ix0 = (long)__builtin_floor(x0), iy0 = (long)__builtin_floor(y0);
    long ix1 = (long)__builtin_ceil(x1), iy1 = (long)__builtin_ceil(y1);
    if (ix0 < 0) ix0 = 0;
    if (iy0 < 0) iy0 = 0;
    if (ix1 > W) ix1 = W;
    if (iy1 > H) iy1 = H;
    if (ix1 <= ix0 || iy1 <= iy0) return 0;
    out[0] = (int)ix0; out[1] = (int)iy0; out[2] = (int)(ix1 - ix0); out[3] = (int)(iy1 - iy0);
    return 1;
}

// b 能否当作收缩后的 renderArea：原点对齐、非空、严格小于附件（等于整张就没有收缩的意义）。
static inline int nvn_subarea_candidate(const int b[4], long W, long H) {
    if (b[0] != 0 || b[1] != 0) return 0;
    if (b[2] <= 0 || b[3] <= 0) return 0;
    if (b[2] > W || b[3] > H) return 0;
    return (b[2] < W) || (b[3] < H);
}
