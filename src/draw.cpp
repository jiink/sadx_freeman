// Small immediate-mode drawing helpers built on Ninja's 3D primitive calls.
// Must be called from a display function (current matrix = view matrix).
#include "common.h"
#include <stdarg.h>
#include <stdio.h>

static void SetColor(NJS_COLOR* c, int n, uint32_t argb)
{
	for (int i = 0; i < n; i++)
		c[i].color = argb;
}

static uint32_t Attr(uint32_t argb)
{
	return ((argb >> 24) < 0xFF) ? NJD_TRANSPARENT : 0;
}

void Draw_Line(const NJS_VECTOR& a, const NJS_VECTOR& b, uint32_t argb)
{
	NJS_POINT3 p[2] = { a, b };
	NJS_COLOR c[2];
	SetColor(c, 2, argb);
	NJS_POINT3COL pc = { p, c, nullptr, 2 };
	njDrawLine3D(&pc, 1, Attr(argb));
}

// njDrawTriangle3D shows nothing from the player's display task, so triangles are
// queued for Fx_Flush (studio.cpp), which draws them through the device directly.
void Draw_Tri(const NJS_VECTOR& a, const NJS_VECTOR& b, const NJS_VECTOR& c3, uint32_t argb)
{
	Fx_Tri(a, b, c3, argb);
}

// Box from a center and three half-extent axis vectors.
void Draw_Box(const NJS_VECTOR& o, const NJS_VECTOR& ax, const NJS_VECTOR& ay, const NJS_VECTOR& az, uint32_t argb)
{
	NJS_VECTOR v[8];
	for (int i = 0; i < 8; i++)
		v[i] = o + ax * ((i & 1) ? 1.0f : -1.0f) + ay * ((i & 2) ? 1.0f : -1.0f) + az * ((i & 4) ? 1.0f : -1.0f);
	static const int faces[6][4] = { { 0, 1, 3, 2 }, { 4, 6, 7, 5 }, { 0, 4, 5, 1 }, { 2, 3, 7, 6 }, { 0, 2, 6, 4 }, { 1, 5, 7, 3 } };
	// Simple fixed shading per face so the shape reads without lighting.
	static const float shade[6] = { 0.75f, 0.75f, 0.55f, 1.0f, 0.65f, 0.85f };
	for (int f = 0; f < 6; f++)
	{
		uint32_t a = argb >> 24;
		uint32_t r = (uint32_t)(((argb >> 16) & 0xFF) * shade[f]);
		uint32_t g = (uint32_t)(((argb >> 8) & 0xFF) * shade[f]);
		uint32_t b = (uint32_t)((argb & 0xFF) * shade[f]);
		uint32_t col = (a << 24) | (r << 16) | (g << 8) | b;
		Draw_Tri(v[faces[f][0]], v[faces[f][1]], v[faces[f][2]], col);
		Draw_Tri(v[faces[f][0]], v[faces[f][2]], v[faces[f][3]], col);
	}
}

void Draw_Explosion(const NJS_VECTOR& at, float scale)
{
	CreateFlash2(at.x, at.y, at.z, scale);
}

void Draw_Text(int col, int row, uint32_t argb, const char* fmt, ...)
{
	char buf[256];
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(buf, sizeof(buf), fmt, ap);
	va_end(ap);
	SetDebugFontColor((int)argb);
	DisplayDebugString(NJM_LOCATION(col, row), buf);
}
