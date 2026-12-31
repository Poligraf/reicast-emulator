#!/bin/sh
# volume_test.sh: the cutting of shadow volumes (cut_volumes in rend/mali/mali.cpp, compiled from there): for random triangles and points
# on the screen, the faces in front of any depth of the scene must be the same ones before and after. MUTANT=1 must fail.
set -e
HERE=$(cd "$(dirname "$0")" && pwd); W=$(mktemp -d); trap 'rm -rf "$W"' EXIT
{ cat <<'C'
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>
typedef unsigned u32; typedef unsigned char u8;
struct ModTriangle { float x0,y0,z0,x1,y1,z1,x2,y2,z2; };
struct ISP_Modvol { u32 id, DepthMode, CullMode; };
template<class T> struct List { std::vector<T> v; int used() const { return v.size(); } const T* head() const { return &v[0]; } };
struct rend_context { List<ModTriangle> modtrig; List<ISP_Modvol> global_param_mvo; };
struct Volume { u32 first, count; u8 mode, cull; };
struct Frame { float z_scene; std::vector<ModTriangle> mod; std::vector<Volume> vol; };
C
sed -n '/^struct P3 {/,/^bool mali_process(/p' "$HERE/../../rend/mali/mali.cpp" | sed '$d'
cat <<'C'
static double rnd(double a, double b) { return a + (b - a) * drand48(); }
/* depth of the triangle at a point, or -1 beside it; d: how far the point is from the nearest edge, in barycentric units */
static double at(const ModTriangle& t, double x, double y, double& d)
{
	const double k = (double)(t.x1 - t.x0) * (t.y2 - t.y0) - (double)(t.x2 - t.x0) * (t.y1 - t.y0);
	d = 1; if (k == 0) return -1;
	const double u = ((x - t.x0) * (t.y2 - t.y0) - (t.x2 - t.x0) * (y - t.y0)) / k, v = ((t.x1 - t.x0) * (y - t.y0) - (x - t.x0) * (t.y1 - t.y0)) / k, w = 1 - u - v;
	const double m = u < v ? (u < w ? u : w) : (v < w ? v : w);
	d = m < 0 ? -m : m;
	return m < 0 ? -1 : t.z0 * w + t.z1 * u + t.z2 * v;
}
int main()
{
	long bad = 0, n = 0;
	for (int k = 0; k < 20000; k++)
	{
		rend_context r; Frame f; f.z_scene = 1;
		ModTriangle t; float* p = &t.x0;
		for (int i = 0; i < 3; i++) { p[i*3] = rnd(-200, 840); p[i*3+1] = rnd(-200, 680); const int c = lrand48() % 4; p[i*3+2] = c == 0 ? 100000 : c == 1 ? rnd(1, 8) : rnd(0, 1); }
		r.modtrig.v.push_back(t);
		ISP_Modvol a = { 0, (u32)(k % 3), 0 }, e = { 1, 0, 0 }; r.global_param_mvo.v.push_back(a); r.global_param_mvo.v.push_back(e);
		cut_volumes(f, r);
		if (f.vol.size() != 1 || f.vol[0].count != f.mod.size()) { bad++; continue; }
		for (size_t i = 0; i < f.mod.size() * 9; i += 3) if ((&f.mod[0].x0)[i + 2] > 1.001f) bad++;
		for (int q = 0; q < 50; q++)
		{
			const double x = rnd(0, 640), y = rnd(0, 480), s = rnd(0, 1);
			double d, dm = 1, z = at(t, x, y, d); dm = d; int c = 0;
			bool close = false;
			for (size_t i = 0; i < f.mod.size(); i++) { const double o = at(f.mod[i], x, y, d); if (d < 1e-3) close = true; if (o >= 0) { if (o - s < 1e-3 && s - o < 1e-3) close = true; c += o > s; } }
			if (close || dm < 1e-3 || (z >= 0 && z - s < 1e-3 && s - z < 1e-3)) continue;      /* on an edge or in the plane: rounding decides */
			n++; if (c != (z > s)) bad++;
		}
	}
	printf("%ld points, %ld wrong\n%s\n", n, bad, bad || n < 500000 ? "FAIL" : "ok");
	return bad || n < 500000;
}
C
} > "$W/t.cpp"
[ -z "$MUTANT" ] || sed -i 's/put(f.mod, u, c, w); }/}/; s/ put(f.mod, u, c, w);//' "$W/t.cpp"
g++ -O1 -fsanitize=address,undefined -o "$W/t" "$W/t.cpp" && "$W/t"
