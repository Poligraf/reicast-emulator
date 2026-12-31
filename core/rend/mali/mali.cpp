/* mali.cpp: lists of draws from the TA's lists (ta thread), and their drawing (gl thread). mali.h explains the split.
 * What it does for a Mali-400, compared to rend/gles:
 *   neighbouring polygons with the same state are one draw call; the state is set only when it changes
 *   tile clipping to the inside of a box is the scissor instead of a discard in every pixel
 *   a plain background is the clear colour instead of a layer of pixels
 *   a program has only the inputs it uses; fog's logarithm uses a medium precision input
 *   uniforms are set when a program is used and its values are old, not for every program in every frame */
#include "mali.h"
#include "pandory/pandory.h"
#include "hw/pvr/pvr_regs.h"
#include <GLES2/gl2.h>
#include <malloc.h>
#include <algorithm>
#include <math.h>

extern int screen_width, screen_height;
bool gl_init(void*, void*);
bool ta_parse_vdrc(TA_context* ctx);

u8* Arena::get(u32 bytes)
{
	bytes = (bytes + 63) & ~63;
	total += bytes;
	while (at < chunks.size() && used + bytes > chunks[at].size) { at++; used = 0; }
	if (at == chunks.size())
	{
		Chunk c;
		c.size = std::max(bytes, 1024u * 1024);
		c.p = (u8*)memalign(64, c.size);
		verify(c.p != 0);
		chunks.push_back(c);
		used = 0;
	}
	u8* p = chunks[at].p + used;
	used += bytes;
	return p;
}
void Arena::reset()
{
	/* more than 2 MB was a loading scene: give the rest back */
	while (chunks.size() > 2 || (chunks.size() && chunks.back().size > 1024 * 1024)) { free(chunks.back().p); chunks.pop_back(); }
	at = used = total = 0;
}

/* ---- ta thread ---- */
enum { P_FOG = 0, P_OFFSET = 2, P_SHAD = 3, P_NOTEXA = 5, P_ALPHA = 6, P_TEX = 7, P_TEST = 8, P_CLIPOUT = 9, P_N = 1 << 10 };

static void make_draw(Draw& d, const PolyParam& p, int type, bool sorted)
{
	const TSP t = p.tsp;
	const bool tex = p.pcw.Texture && p.texid != (u32)-1;
	u32 fog = t.FogCtrl, offset = p.pcw.Offset, shad = t.ShadInstr, notexa = t.IgnoreTexA, alpha = t.UseAlpha;
	if (!tex) offset = shad = notexa = 0;
	else if (shad < 2) alpha = 1;                       /* the texture's alpha replaces it */
	if (fog == 1 && !offset) fog = 2;                   /* fog of the vertices lives in the offset colour */
	/* clip */
	d.clip = 0; d.clip_out = 0;
	const u32 mode = p.tileclip >> 28;
	if (mode >= 2 && settings.rend.Clipping)
	{
		const u32 v = p.tileclip, x0 = v & 63, x1 = v >> 6 & 63, y0 = v >> 12 & 31, y1 = v >> 17 & 31;
		if (x0 || y0 || x1 * 32 + 32 < 640 || y1 * 32 + 32 < 480)
		{
			d.clip = (v & 0x3FFFFF) | 0x80000000;
			d.clip_out = mode & 1;
		}
	}
	d.prog = fog << P_FOG | offset << P_OFFSET | shad << P_SHAD | notexa << P_NOTEXA | alpha << P_ALPHA | (u32)tex << P_TEX
		| (u32)(type == ListType_Punch_Through) << P_TEST | (u32)d.clip_out << P_CLIPOUT;
	d.tex = tex ? p.texid : ~0u;
	d.sampler = 0;
	if (tex)
	{
		const bool mips = p.tcw.MipMapped && settings.rend.UseMipmaps && t.TexU == t.TexV && !(p.tcw.ScanOrder && p.tcw.PixelFmt != 5 && p.tcw.PixelFmt != 6);
		d.sampler = t.ClampU | (t.FlipU & ~t.ClampU) << 1 | t.ClampV << 2 | (t.FlipV & ~t.ClampV) << 3 | (t.FilterMode != 0) << 4 | (mips && t.FilterMode) << 5;
	}
	d.blend = type == ListType_Translucent ? t.SrcInstr | t.DstInstr << 3 : 1;
	d.cull = p.isp.CullMode < 2 ? 0 : p.isp.CullMode;
	d.depth = sorted || type == ListType_Punch_Through ? 6 : p.isp.DepthMode;
	d.zwrite = !sorted && !p.isp.ZWriteDis;
	d.shadow = p.pcw.Shadow;
	d.near_part = p.tileclip >> 27 & 1;
}

static void make_list(std::vector<Draw>& out, const List<PolyParam>& l, const u16* idx, int type, bool sorted)
{
	const PolyParam* p = l.head();
	Draw d;
	out.clear();
	for (int n = l.used(); n > 0; n--, p++)
	{
		if (p->count <= 2) continue;
		pprof.draws_in++;
		make_draw(d, *p, type, sorted);
		d.first = p->first; d.count = p->count;
		if (popt.merge && out.size() > (type == ListType_Opaque))          /* the background plane stays alone */
		{
			/* two or three indices join two strips that follow each other: end, start, (start again for the winding) */
			Draw& o = out.back();
			const u32 end = o.first + o.count, gap = d.first - end;
			if ((gap == 2 || gap == 3) && o.same(d) && idx[end + 1] == idx[d.first]) { o.count = d.first + d.count - o.first; continue; }
		}
		out.push_back(d);
	}
}

struct Tri { u16 id[3]; u16 pp; float z; bool operator<(const Tri& o) const { return z < o.z; } };

/* every translucent triangle by its farthest corner */
static void sort_triangles(Frame& f, const rend_context& r)
{
	static std::vector<Tri> t;
	static std::vector<Draw> state;
	const List<PolyParam>& l = r.global_param_tr;
	const Vertex* v = r.verts.head();
	const u16* idx = r.idx.head();
	t.clear(); state.clear(); f.tr.clear(); f.tris.clear();
	for (int i = 0; i < l.used(); i++)
	{
		const PolyParam& p = l.head()[i];
		if (p.count <= 2) continue;
		pprof.draws_in++;
		Draw d;
		make_draw(d, p, ListType_Translucent, true);
		if (state.empty() || !state.back().same(d)) state.push_back(d);
		const u32 a = idx[p.first];
		for (u32 k = 0; k + 2 < p.count; k++)
		{
			const u32 flip = k & 1;
			Tri x = { { (u16)(a + k + (flip ? 2 : 0)), (u16)(a + k + 1), (u16)(a + k + (flip ? 0 : 2)) }, (u16)(state.size() - 1),
				std::min(std::min(v[a + k].z, v[a + k + 1].z), v[a + k + 2].z) };
			t.push_back(x);
		}
	}
	std::stable_sort(t.begin(), t.end());
	f.tris.resize(t.size() * 3);
	for (u32 i = 0; i < t.size(); i++)
	{
		memcpy(&f.tris[i * 3], t[i].id, 6);
		const Draw& d = state[t[i].pp];
		if (i && (t[i].pp == t[i - 1].pp || f.tr.back().same(d))) { f.tr.back().count += 3; continue; }
		f.tr.push_back(d);
		f.tr.back().first = i * 3;
		f.tr.back().count = 3;
	}
}

static bool by_z(const PolyParam& a, const PolyParam& b) { return a.zvZ < b.zvZ; }
static void sort_strips(rend_context& r)
{
	const Vertex* v = r.verts.head();
	PolyParam* p = r.global_param_tr.head();
	const int n = r.global_param_tr.used();
	for (int i = 0; i < n; i++)
	{
		p[i].zvZ = 0;
		if (p[i].count < 3) continue;
		const Vertex* a = v + r.idx.head()[p[i].first];
		float z = a->z;
		for (u32 k = 1; k < p[i].count; k++) z = std::min(z, a[k].z);
		p[i].zvZ = z;
	}
	std::stable_sort(p, p + n, by_z);
}

/* The depth buffer must get a straight-line function of 1/w: only that stays right between the corners of a polygon (a square root bent
 * large grounds through each other and moved the shadows on them). But one near thing, such as the score at 1/w = 7 over a street below
 * 0.1, leaves the street a few percent of the range, too little for the Mali. So: where the polygons leave a wide gap, those in front
 * of it get the last eighth of the range for themselves and the scene the rest. Marked in bit 27 of tileclip, which the console does not use. */
static void split_depth(Frame& f, rend_context& r)
{
	struct Span { float lo, hi; PolyParam* p; bool plane, shadow; };
	static std::vector<Span> s;
	const Vertex* v = r.verts.head();
	const u16* idx = r.idx.head();
	List<PolyParam>* const l[3] = { &r.global_param_op, &r.global_param_pt, &r.global_param_tr };
	u32 all = 0;
	s.clear();
	for (int k = 0; k < 3; k++)
		for (int i = 0; i < l[k]->used(); i++)
		{
			PolyParam& p = l[k]->head()[i];
			p.tileclip &= ~(1u << 27);
			if (p.count <= 2) continue;
			Span x = { 1e30f, 0, &p, k == 0 && i == 0, k == 0 && p.pcw.Shadow };      /* the first is the background plane */
			for (u32 n = 0; n < p.count; n++)
			{
				const float z = v[idx[p.first + n]].z;
				if (z < 1048576.0f) { if (z < x.lo) x.lo = z; if (z > x.hi) x.hi = z; }
			}
			if (x.hi <= 0) continue;
			s.push_back(x); all += !x.plane;
		}
	float zmax = r.fZ_max;
	if (!(zmax >= 0) || zmax > 1048576.0f) zmax = 10 * 1024;
	f.z_scene = f.z_max = zmax;
	struct Nearer { bool operator()(const Span& a, const Span& b) const { return a.hi > b.hi; } };
	std::sort(s.begin(), s.end(), Nearer());
	if (!s.empty()) f.z_scene = f.z_max = s[0].hi;     /* fZ_max is never below 1 */
	float lo = 1e30f, best = 4;                         /* a gap below a factor of 4 is not worth it */
	u32 cut = 0, seen = 0;
	for (u32 i = 0; i < s.size(); i++)
	{
		if (i && !s[i].plane && s[i].hi * best < lo) { best = lo / s[i].hi; cut = i; }
		seen += !s[i].plane;
		if (s[i].plane || seen * 2 > all || (s[i].shadow && r.modtrig.used())) break;      /* this is the scene, all behind it too */
		lo = std::min(lo, s[i].lo);
	}
	static const bool off = getenv("PANDORY_ONE_DEPTH") != NULL, say = getenv("PANDORY_ZLOG") != NULL;
	if (cut && !off)
	{
		f.z_scene = s[cut].hi;
		for (u32 i = 0; i < cut; i++) s[i].p->tileclip |= 1u << 27;
	}
	if (say) printf("depth: scene to %g, all to %g, %u of %u polygons near, %d volume triangles\n", f.z_scene, f.z_max, off ? 0 : cut, (u32)s.size(), r.modtrig.used());
}

struct P3 { float x, y, z; };
/* where the edge from a (behind z) to b (in front) meets z; always computed in this direction, so that neighbours share the point */
static P3 cross(const P3& a, const P3& b, float z)
{
	const float t = (z - a.z) / (b.z - a.z);
	P3 o = { a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t, z };
	return o;
}
static void put(std::vector<ModTriangle>& out, const P3& a, const P3& b, const P3& c)
{
	ModTriangle t = { a.x, a.y, a.z, b.x, b.y, b.z, c.x, c.y, c.z };
	out.push_back(t);
}
/* Shadow volumes reach far in front of everything that is drawn (Jet Set Radio: corners at 1/w = 100000). Outside the depth range the GPU
 * would cut them off and the count of faces in front of a pixel would be wrong, so what is nearer than the scene is laid flat just in
 * front of it. 1/w is linear on the screen: this is plain 2D cutting. */
static void cut_volumes(Frame& f, const rend_context& r)
{
	f.mod.clear(); f.vol.clear();
	const ISP_Modvol* p = r.global_param_mvo.head();
	const ModTriangle* m = r.modtrig.head();
	const float z = f.z_scene * 1.0004f;                /* inside the 1.001 of set_uniforms() */
	for (int i = 0; i + 1 < r.global_param_mvo.used(); i++)
	{
		const u32 mode = p[i].DepthMode, end = p[i + 1].id;
		if (mode > 2) continue;
		Volume o = { (u32)f.mod.size(), 0, (u8)mode, (u8)p[i].CullMode };
		for (u32 at = p[i].id; at < end; at++)
		{
			P3 a[3];
			memcpy(a, &m[at], sizeof(a));
			int n = 0;
			for (int k = 0; k < 3; k++) n += a[k].z > z;
			if (n == 0) f.mod.push_back(m[at]);
			else if (n == 3) { a[0].z = a[1].z = a[2].z = z; put(f.mod, a[0], a[1], a[2]); }
			else
			{
				int k = 0;                              /* the corner that is alone on its side; the order of the corners stays */
				while ((a[k].z > z) != (n == 1)) k++;
				P3 b = a[(k + 1) % 3], c = a[(k + 2) % 3], s = a[k];
				const P3 u = n == 1 ? cross(b, s, z) : cross(s, b, z), w = n == 1 ? cross(c, s, z) : cross(s, c, z);
				if (n == 1) s.z = z; else b.z = c.z = z;
				put(f.mod, s, u, w); put(f.mod, u, b, c); put(f.mod, u, c, w);
			}
			if (mode) { o.count = f.mod.size() - o.first; f.vol.push_back(o); o.first = f.mod.size(); }
		}
		if (!mode) { o.count = f.mod.size() - o.first; if (o.count) f.vol.push_back(o); }
	}
}

bool mali_process(TA_context* ctx, Frame& f)
{
	f.ctx = ctx;
	f.tex.clear(); f.mem.reset();
	f.op.clear(); f.pt.clear(); f.tr.clear();
	if (ctx->rend.isRTT) return false;                  /* not supported by this version of reicast */
	ctx->rend_inuse.Lock();
	ctx->MarkRend();
	maltex_begin(&f);
	const bool ok = ta_parse_vdrc(ctx);                 /* calls maltex_get for each textured polygon */
	rend_context& r = ctx->rend;
	const u32 textured = r.global_param_op.head()->pcw.Texture;
	if (ok && textured) r.global_param_op.head()->texid = maltex_get(r.global_param_op.head()->tsp, r.global_param_op.head()->tcw);
	maltex_end();
	if (!ok) return false;
	if (r.Overrun) printf("ta: too much in one picture, the rest is missing\n");

	/* the background plane: polygon 0, vertices 0 to 3 */
	const Vertex* v = r.verts.head();
	f.clear_bg = popt.merge && !textured && !memcmp(v[0].col, v[1].col, 4) && !memcmp(v[1].col, v[2].col, 4) && v[0].z > 0 && !r.global_param_op.head()->isp.ZWriteDis;
	f.sorted = r.isAutoSort && popt.sort;
	if (r.isAutoSort && !f.sorted) sort_strips(r);
	split_depth(f, r);
	if (popt.shadows) cut_volumes(f, r);
	else { f.mod.clear(); f.vol.clear(); }
	make_list(f.op, r.global_param_op, r.idx.head(), ListType_Opaque, false);
	make_list(f.pt, r.global_param_pt, r.idx.head(), ListType_Punch_Through, false);
	if (f.sorted) sort_triangles(f, r);
	else make_list(f.tr, r.global_param_tr, r.idx.head(), ListType_Translucent, r.isAutoSort);
	return true;
}

/* ---- gl thread ---- */
enum { A_POS, A_COL, A_SPC, A_UV };
static const u32 kCull[4] = { 0, 0, GL_FRONT, GL_BACK };
static const u32 kDepth[8] = { GL_NEVER, GL_LESS, GL_EQUAL, GL_LEQUAL, GL_GREATER, GL_NOTEQUAL, GL_GEQUAL, GL_ALWAYS };
static const u32 kSrc[8] = { GL_ZERO, GL_ONE, GL_DST_COLOR, GL_ONE_MINUS_DST_COLOR, GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA, GL_DST_ALPHA, GL_ONE_MINUS_DST_ALPHA };
static const u32 kDst[8] = { GL_ZERO, GL_ONE, GL_SRC_COLOR, GL_ONE_MINUS_SRC_COLOR, GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA, GL_DST_ALPHA, GL_ONE_MINUS_DST_ALPHA };

struct Uniforms { float scale[4], depth[2], depth_near[2], alpha_ref, fog_density, fog_ram[3], fog_vert[3], fog_coef[2]; };
struct Prog
{
	GLuint id;
	GLint scale, depth, alpha_ref, clip, fog_density, fog_ram, fog_vert, fog_coef;
	u32 seen;                       /* the uniforms' version it has */
	u32 clip_seen;
	int near_seen;                  /* which depth it has: 0 the scene's, 1 the near part's */
};
static Prog progs[P_N], mv_prog;
static Uniforms uni;
static u32 uni_version = 1;
static GLuint vbo_vert, vbo_idx, vbo_tris, vbo_mod;
struct GlTex { GLuint name; u8 sampler; };
static std::vector<GlTex> texs;

static const char* const kVs =
	"uniform highp vec4 scale;uniform highp vec2 depth;\n"
	"attribute highp vec3 in_pos;\n"
	"#if MODVOL==0\n"
	"attribute lowp vec4 in_base;varying lowp vec4 v_base;\n"
	"#endif\n"
	"#if TEX==1\n"
	"attribute mediump vec2 in_uv;varying mediump vec2 v_uv;\n"
	"#endif\n"
	"#if OFFSET==1\n"
	"attribute lowp vec4 in_offs;varying lowp vec4 v_offs;\n"
	"#endif\n"
	"#if FOGZ==1\n"
	"uniform highp float fog_density;varying mediump float v_fog;\n"
	"#endif\n"
	"void main(){\n"
	"#if MODVOL==0\n"
	"	v_base=in_base;\n"
	"#endif\n"
	"#if TEX==1\n"
	"	v_uv=in_uv;\n"
	"#endif\n"
	"#if OFFSET==1\n"
	"	v_offs=in_offs;\n"
	"#endif\n"
	"#if FOGZ==1\n"
	"	v_fog=in_pos.z*fog_density;\n"
	"#endif\n"
	"	highp float w=1.0/in_pos.z;\n"
	"#if MODVOL==1\n"
	"	gl_Position=vec4(in_pos.xy*scale.xy-scale.zw,in_pos.z*depth.x+depth.y,1.0);\n"      /* only a place on the screen: no perspective needed */
	"#else\n"
	"	gl_Position=vec4((in_pos.xy*scale.xy-scale.zw)*w,depth.x+depth.y*w,w);\n"
	"#endif\n"
	"#ifdef ZQ\n"
	"	gl_Position.z=floor((gl_Position.z/gl_Position.w)*ZQ+0.5)/ZQ*gl_Position.w;\n"
	"#endif\n"
	"}\n";
static const char* const kFs =
	"precision mediump float;\n"
	"uniform sampler2D tex;\n"
	"varying lowp vec4 v_base;\n"
	"#if TEX==1\n"
	"varying mediump vec2 v_uv;\n"
	"#endif\n"
	"#if OFFSET==1\n"
	"varying lowp vec4 v_offs;\n"
	"#endif\n"
	"#if FOGZ==1\n"
	"varying mediump float v_fog;uniform lowp vec3 fog_ram;uniform mediump vec2 fog_coef;\n"
	"lowp float fog(){return clamp(fog_coef.y*log2(clamp(v_fog,0.0,127.99))+fog_coef.x,0.001,1.0);}\n"
	"#endif\n"
	"#if FOG==1\n"
	"uniform lowp vec3 fog_vert;\n"
	"#endif\n"
	"#if TEST==1\n"
	"uniform lowp float alpha_ref;\n"
	"#endif\n"
	"#if CLIPOUT==1\n"
	"uniform mediump vec4 clip;\n"
	"#endif\n"
	"void main(){\n"
	"#if CLIPOUT==1\n"
	"	if(gl_FragCoord.x>=clip.x&&gl_FragCoord.x<=clip.z&&gl_FragCoord.y>=clip.y&&gl_FragCoord.y<=clip.w)discard;\n"
	"#endif\n"
	"	lowp vec4 c=v_base;\n"
	"#if ALPHA==0\n"
	"	c.a=1.0;\n"
	"#endif\n"
	"#if FOG==3\n"
	"	c=vec4(fog_ram,fog());\n"
	"#endif\n"
	"#if TEX==1\n"
	"	lowp vec4 t=texture2D(tex,v_uv);\n"
	"#if NOTEXA==1\n"
	"	t.a=1.0;\n"
	"#endif\n"
	"#if SHAD==0\n"
	"	c=t;\n"
	"#elif SHAD==1\n"
	"	c=vec4(c.rgb*t.rgb,t.a);\n"
	"#elif SHAD==2\n"
	"	c.rgb=mix(c.rgb,t.rgb,t.a);\n"
	"#else\n"
	"	c*=t;\n"
	"#endif\n"
	"#if OFFSET==1\n"
	"	c.rgb+=v_offs.rgb;\n"
	"#if FOG==1\n"
	"	c.rgb=mix(c.rgb,fog_vert,v_offs.a);\n"
	"#endif\n"
	"#endif\n"
	"#endif\n"
	"#if FOG==0\n"
	"	c.rgb=mix(c.rgb,fog_ram,fog());\n"
	"#endif\n"
	"#if TEST==1\n"
	"	if(alpha_ref>c.a)discard;\n"
	"#endif\n"
	"	gl_FragColor=c;\n"
	"}\n";
static const char* const kFsMod = "void main(){gl_FragColor=vec4(0.0,0.0,0.0,0.5);}\n";

static GLuint compile(GLuint type, const char* defs, const char* src)
{
	std::string zq = defs;
	if (type == GL_VERTEX_SHADER && getenv("PANDORY_ZQ")) zq += std::string("#define ZQ ") + getenv("PANDORY_ZQ") + ".0\n";
	const char* s[2] = { zq.c_str(), src };
	const GLuint o = glCreateShader(type);
	GLint ok;
	glShaderSource(o, 2, s, 0);
	glCompileShader(o);
	glGetShaderiv(o, GL_COMPILE_STATUS, &ok);
	if (!ok)
	{
		char log[1024] = "";
		glGetShaderInfoLog(o, sizeof(log), 0, log);
		printf("shader: %s\n%s\n", defs, log);
		die("a shader does not compile");
	}
	return o;
}
static void build(Prog& p, int key, bool modvol)
{
	char defs[256];
	const int fog = key & 3;
	snprintf(defs, sizeof(defs), "#define MODVOL %d\n#define FOG %d\n#define FOGZ %d\n#define OFFSET %d\n#define SHAD %d\n#define NOTEXA %d\n#define ALPHA %d\n"
		"#define TEX %d\n#define TEST %d\n#define CLIPOUT %d\n", modvol, modvol ? 2 : fog, !modvol && (fog == 0 || fog == 3), key >> P_OFFSET & 1, key >> P_SHAD & 3,
		key >> P_NOTEXA & 1, key >> P_ALPHA & 1, key >> P_TEX & 1, key >> P_TEST & 1, key >> P_CLIPOUT & 1);
	const GLuint v = compile(GL_VERTEX_SHADER, defs, kVs), f = compile(GL_FRAGMENT_SHADER, defs, modvol ? kFsMod : kFs);
	p.id = glCreateProgram();
	glAttachShader(p.id, v); glAttachShader(p.id, f);
	glBindAttribLocation(p.id, A_POS, "in_pos"); glBindAttribLocation(p.id, A_COL, "in_base");
	glBindAttribLocation(p.id, A_SPC, "in_offs"); glBindAttribLocation(p.id, A_UV, "in_uv");
	glLinkProgram(p.id);
	GLint ok;
	glGetProgramiv(p.id, GL_LINK_STATUS, &ok);
	if (!ok)
	{
		char log[1024] = "";
		glGetProgramInfoLog(p.id, sizeof(log), 0, log);
		printf("program %x: %s\n", key, log);
		die("a shader program does not link");
	}
	glDeleteShader(v); glDeleteShader(f);
	glUseProgram(p.id);
	glUniform1i(glGetUniformLocation(p.id, "tex"), 0);
	p.scale = glGetUniformLocation(p.id, "scale"); p.depth = glGetUniformLocation(p.id, "depth");
	p.alpha_ref = glGetUniformLocation(p.id, "alpha_ref"); p.clip = glGetUniformLocation(p.id, "clip");
	p.fog_density = glGetUniformLocation(p.id, "fog_density"); p.fog_ram = glGetUniformLocation(p.id, "fog_ram");
	p.fog_vert = glGetUniformLocation(p.id, "fog_vert"); p.fog_coef = glGetUniformLocation(p.id, "fog_coef");
	p.seen = p.clip_seen = 0;
}
static void use(Prog& p)
{
	glUseProgram(p.id);
	if (p.seen == uni_version) return;
	p.seen = uni_version;
	p.clip_seen = 0;
	glUniform4fv(p.scale, 1, uni.scale);
	glUniform2fv(p.depth, 1, uni.depth);
	p.near_seen = 0;
	if (p.alpha_ref >= 0) glUniform1f(p.alpha_ref, uni.alpha_ref);
	if (p.fog_density >= 0) glUniform1f(p.fog_density, uni.fog_density);
	if (p.fog_ram >= 0) glUniform3fv(p.fog_ram, 1, uni.fog_ram);
	if (p.fog_vert >= 0) glUniform3fv(p.fog_vert, 1, uni.fog_vert);
	if (p.fog_coef >= 0) glUniform2fv(p.fog_coef, 1, uni.fog_coef);
}

/* fog = B log2(z) + A, fitted to the console's table; the ends, where fog begins and is full, count 10000 times */
static void fit_fog(const u8* y8, float* coef)
{
	double n = 0, sxy = 0, sy = 0, sx = 0, sxx = 0;
	for (int i = 0; i < 128; i++)
	{
		const double y = y8[i] / 255.0, before = i ? y8[i - 1] / 255.0 : -1, after = i < 127 ? y8[i + 1] / 255.0 : -1;
		if ((y == 1 && after == 1) || (y == 0 && before == 0)) continue;
		const double w = (y != 1 && before == 1) || (y != 0 && after == 0) ? 10000 : 1;
		const double x = log(pow(2.0, i >> 4) * (1 + (i & 15) / 16.0));
		n += w; sxy += w * y * x; sy += w * y; sx += w * x; sxx += w * x * x;
	}
	const double d = n * sxx - sx * sx;
	const double b = d > 1e-9 ? (n * sxy - sy * sx) / d : 0;
	coef[0] = n ? (sy - b * sx) / n : 0;
	coef[1] = b * log(2.0);
}

bool mali_init()
{
	if (!gl_init(0, 0)) return false;
	extern bool pandory_no_gl;
	if (pandory_no_gl) return true;
	glGenBuffers(1, &vbo_vert); glGenBuffers(1, &vbo_idx); glGenBuffers(1, &vbo_tris); glGenBuffers(1, &vbo_mod);
	glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
	build(mv_prog, 0, true);
	return true;
}

static void upload(const Frame& f)
{
	for (u32 i = 0; i < f.tex.size(); i++)
	{
		const TexOp& o = f.tex[i];
		if (o.handle >= texs.size()) { const GlTex none = { 0, 0xFF }; texs.resize(o.handle + 64, none); }
		GlTex& t = texs[o.handle];
		if (o.op == TexOp::DELETE)
		{
			if (t.name) glDeleteTextures(1, &t.name);
			t.name = 0;
			continue;
		}
		if (!t.name) { glGenTextures(1, &t.name); t.sampler = 0xFF; }
		glBindTexture(GL_TEXTURE_2D, t.name);
		const u32 fmt = o.type == GL_UNSIGNED_SHORT_5_6_5 ? GL_RGB : GL_RGBA;
		const u16* p = o.data;
		for (u32 l = 0, w = o.w, h = o.h; l < o.levels; l++, p += w * h, w /= 2, h /= 2) glTexImage2D(GL_TEXTURE_2D, l, fmt, w, h, 0, fmt, o.type, p);
	}
}

static u32 rgba(const u8* bgra, float* c) { c[0] = bgra[2] / 255.f; c[1] = bgra[1] / 255.f; c[2] = bgra[0] / 255.f; return 0; }
static struct { int x, y, w, h; } base_scissor;
static float dc2s;
static int offs_x;

static void set_uniforms(const rend_context& r, const Frame& f)
{
	const RegSnap& g = r.regs;
	Uniforms u;
	memset(&u, 0, sizeof(u));
	float sx = g.scale_x, sy = g.scale_y;
	if (g.pixel_double) sx *= 0.5f;
	if (g.hscale) sx *= 2;
	u.scale[0] = 2.0f / (screen_width / dc2s * sx);
	u.scale[1] = -2 / (480 * sy);
	u.scale[2] = 1 - 2 * ((screen_width - dc2s * 640) / 2) / screen_width;
	u.scale[3] = -1;
	/* z / w = depth.x / w + depth.y, from -1 (far) to 1 */
	const float top = f.z_max * 1.001f, scene = f.z_scene * 1.001f;
	const bool two = f.z_scene < f.z_max;
	u.depth[0] = (two ? 1.75f : 2.0f) / scene; u.depth[1] = -1;
	u.depth_near[0] = two ? 0.24f / top : u.depth[0]; u.depth_near[1] = two ? 0.76f : -1;
	rgba((const u8*)&g.fog_col_vert, u.fog_vert);
	rgba((const u8*)&g.fog_col_ram, u.fog_ram);
	u.fog_density = ((g.fog_density >> 8 & 255) / 128.0f) * powf(2.0f, (s8)(g.fog_density & 255));
	static u32 fog_seen = ~0u;
	static float coef[2];
	if (fog_seen != g.fog_version) { fog_seen = g.fog_version; fit_fog(g.fog_table, coef); }
	u.fog_coef[0] = coef[0]; u.fog_coef[1] = coef[1];
	u.alpha_ref = (g.pt_alpha_ref & 255) / 255.0f;
	if (memcmp(&u, &uni, sizeof(u))) { uni = u; uni_version++; }

	/* the visible rectangle */
	float cx = sx, cy = sy;
	if (g.pixel_double) cx *= 0.5f;
	base_scissor.x = offs_x + r.fb_X_CLIP.min / cx;
	base_scissor.y = r.fb_Y_CLIP.min / cy * dc2s;
	base_scissor.w = (r.fb_X_CLIP.max - r.fb_X_CLIP.min + 1) / cx * dc2s;
	base_scissor.h = (r.fb_Y_CLIP.max - r.fb_Y_CLIP.min + 1) / cy * dc2s;
}

/* what the context is set to; valid within one frame */
static struct { u32 tex, clip; int prog, blend, cull, depth, zwrite, clip_out, shadow; } st;
static bool stencil_marks;           /* the opaque list marks the pixels that take a shadow (bit 7) */
static bool shadow_all;              /* PANDORY_SHADOW_ALL=1: every opaque pixel takes it, as before */

static void scissor(u32 clip)
{
	int x0 = base_scissor.x, y0 = base_scissor.y, x1 = x0 + base_scissor.w, y1 = y0 + base_scissor.h;
	if (clip)
	{
		x0 = std::max(x0, (int)((clip & 63) * 32 * dc2s) + offs_x);
		x1 = std::min(x1, (int)(((clip >> 6 & 63) + 1) * 32 * dc2s) + offs_x);
		y0 = std::max(y0, (int)((480 - (int)((clip >> 17 & 31) + 1) * 32) * dc2s));
		y1 = std::min(y1, (int)((480 - (int)(clip >> 12 & 31) * 32) * dc2s));
	}
	glScissor(x0, y0, std::max(0, x1 - x0), std::max(0, y1 - y0));
}

static void draw_list(const std::vector<Draw>& l, u32 skip, u32 mode)
{
	for (u32 i = skip; i < l.size(); i++)
	{
		const Draw& d = l[i];
		Prog& p = progs[d.prog];
		if (st.prog != d.prog)
		{
			if (!p.id) build(p, d.prog, false);
			use(p);
			st.prog = d.prog;
		}
		const u32 box = d.clip_out ? 0 : d.clip;
		if (st.clip != box) { scissor(box); st.clip = box; }
		if (d.clip_out && p.clip_seen != d.clip)
		{
			p.clip_seen = d.clip;
			glUniform4f(p.clip, (d.clip & 63) * 32 * dc2s + offs_x, (480 - (int)((d.clip >> 17 & 31) + 1) * 32) * dc2s,
				((d.clip >> 6 & 63) + 1) * 32 * dc2s + offs_x, (480 - (int)(d.clip >> 12 & 31) * 32) * dc2s);
		}
		if (d.tex != ~0u)
		{
			if (st.tex != d.tex) { st.tex = d.tex; glBindTexture(GL_TEXTURE_2D, texs[d.tex].name); }
			GlTex& t = texs[d.tex];
			if (t.sampler != d.sampler)
			{
				const u32 s = d.sampler, x = t.sampler == 0xFF ? 0xFF : s ^ t.sampler;
				if (x & 3) glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, s & 1 ? GL_CLAMP_TO_EDGE : s & 2 ? GL_MIRRORED_REPEAT : GL_REPEAT);
				if (x & 12) glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, s & 4 ? GL_CLAMP_TO_EDGE : s & 8 ? GL_MIRRORED_REPEAT : GL_REPEAT);
				if (x & 48)
				{
					glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, s & 32 ? GL_LINEAR_MIPMAP_NEAREST : s & 16 ? GL_LINEAR : GL_NEAREST);
					glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, s & 16 ? GL_LINEAR : GL_NEAREST);
				}
				t.sampler = s;
			}
		}
		if (st.blend != d.blend)
		{
			if (d.blend == 1) glDisable(GL_BLEND);            /* one, zero */
			else
			{
				if (st.blend == 1 || st.blend < 0) glEnable(GL_BLEND);
				glBlendFunc(kSrc[d.blend & 7], kDst[d.blend >> 3]);
			}
			st.blend = d.blend;
		}
		if (st.cull != d.cull)
		{
			if (!d.cull) glDisable(GL_CULL_FACE);
			else { if (st.cull <= 0) glEnable(GL_CULL_FACE); glCullFace(kCull[d.cull]); }
			st.cull = d.cull;
		}
		if (p.near_seen != d.near_part) { p.near_seen = d.near_part; glUniform2fv(p.depth, 1, d.near_part ? uni.depth_near : uni.depth); }
		if (st.depth != d.depth) { st.depth = d.depth; glDepthFunc(kDepth[d.depth]); }
		if (st.zwrite != d.zwrite) { st.zwrite = d.zwrite; glDepthMask(d.zwrite); }
		if (stencil_marks && st.shadow != d.shadow)
		{
			st.shadow = d.shadow;
			const u32 ref = d.shadow || shadow_all ? 0x80 : 0;
			glStencilFunc(GL_ALWAYS, ref, 0x80);
		}
		glDrawElements(mode, d.count, GL_UNSIGNED_SHORT, (void*)(unat)(d.first * 2));
	}
	pprof.draws += l.size() - std::min((u32)l.size(), skip);
}

static void main_arrays()
{
	glBindBuffer(GL_ARRAY_BUFFER, vbo_vert);
	glEnableVertexAttribArray(A_POS); glEnableVertexAttribArray(A_COL); glEnableVertexAttribArray(A_SPC); glEnableVertexAttribArray(A_UV);
	glVertexAttribPointer(A_POS, 3, GL_FLOAT, GL_FALSE, sizeof(Vertex), (void*)offsetof(Vertex, x));
	glVertexAttribPointer(A_COL, 4, GL_UNSIGNED_BYTE, GL_TRUE, sizeof(Vertex), (void*)offsetof(Vertex, col));
	glVertexAttribPointer(A_SPC, 4, GL_UNSIGNED_BYTE, GL_TRUE, sizeof(Vertex), (void*)offsetof(Vertex, spc));
	glVertexAttribPointer(A_UV, 2, GL_FLOAT, GL_FALSE, sizeof(Vertex), (void*)offsetof(Vertex, u));
}

/* modifier volumes: stencil bit 1 counts the faces before the opaque picture (odd: inside), bit 0 collects the volumes' result;
 * bit 7 is set on all opaque pixels. What ends with bits 7 and 0 is darkened. */
static void mv_count(u32 cull)
{
	glEnable(GL_DEPTH_TEST);
	glStencilMask(2);
	glStencilFunc(GL_ALWAYS, 0, 2);
	glStencilOp(GL_KEEP, GL_KEEP, GL_INVERT);
	if (cull < 2) glDisable(GL_CULL_FACE);
	else { glEnable(GL_CULL_FACE); glCullFace(kCull[cull]); }
}
static void mv_sum(u32 mode)
{
	glDisable(GL_DEPTH_TEST);
	glStencilMask(3);
	if (mode == 1) { glStencilFunc(GL_LEQUAL, 1, 3); glStencilOp(GL_ZERO, GL_ZERO, GL_REPLACE); }
	else { glStencilFunc(GL_EQUAL, 1, 3); glStencilOp(GL_ZERO, GL_KEEP, GL_REPLACE); }
}
static void shadows(const Frame& f)
{
	glBindBuffer(GL_ARRAY_BUFFER, vbo_mod);
	glVertexAttribPointer(A_POS, 3, GL_FLOAT, GL_FALSE, 12, 0);
	glDisableVertexAttribArray(A_COL); glDisableVertexAttribArray(A_SPC); glDisableVertexAttribArray(A_UV);
	use(mv_prog);
	scissor(0);
	glDisable(GL_BLEND);
	glDepthMask(GL_FALSE);
	glDepthFunc(GL_GREATER);
	glColorMask(GL_FALSE, GL_FALSE, GL_FALSE, GL_FALSE);
	u32 last = 0;
	for (u32 i = 0; i < f.vol.size(); i++)
	{
		const Volume& o = f.vol[i];
		mv_count(o.cull); glDrawArrays(GL_TRIANGLES, o.first * 3, o.count * 3);
		if (!o.mode) continue;
		const u32 end = o.first + o.count;
		mv_sum(o.mode); glDrawArrays(GL_TRIANGLES, last * 3, (end - last) * 3);
		last = end;
	}
	glDisable(GL_CULL_FACE);
	glDisable(GL_DEPTH_TEST);
	glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
	glEnable(GL_BLEND);
	glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
	glStencilFunc(GL_EQUAL, 0x81, 0x81);
	glStencilMask(3);
	glStencilOp(GL_ZERO, GL_ZERO, GL_ZERO);
	main_arrays();
	glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);          /* the background plane's corners: everything */
	glDisable(GL_STENCIL_TEST);
	glEnable(GL_DEPTH_TEST);
	st.prog = st.blend = st.cull = st.depth = st.zwrite = -1;
	st.clip = 0;
}

void mali_draw(Frame& f)
{
	extern bool pandory_no_gl;
	if (pandory_no_gl) return;
	const u64 t0 = pandory_profiling ? pandory_ns() : 0;
	upload(f);
	if (!f.ctx) return;             /* nothing to draw: a picture into a texture (Crazy Taxi 2), or one that could not be read */
	const rend_context& r = f.ctx->rend;
	dc2s = screen_height / 480.0f;
	offs_x = (screen_width - dc2s * 640) / 2 + 0.5f;
	glBindBuffer(GL_ARRAY_BUFFER, vbo_vert);
	glBufferData(GL_ARRAY_BUFFER, r.verts.bytes(), r.verts.head(), GL_STREAM_DRAW);
	glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, vbo_idx);
	glBufferData(GL_ELEMENT_ARRAY_BUFFER, r.idx.bytes(), r.idx.head(), GL_STREAM_DRAW);
	if (f.sorted && !f.tris.empty())
	{
		glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, vbo_tris);
		glBufferData(GL_ELEMENT_ARRAY_BUFFER, f.tris.size() * 2, &f.tris[0], GL_STREAM_DRAW);
		glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, vbo_idx);
	}
	const bool mod = !f.vol.empty();
	if (mod)
	{
		glBindBuffer(GL_ARRAY_BUFFER, vbo_mod);
		glBufferData(GL_ARRAY_BUFFER, f.mod.size() * sizeof(ModTriangle), &f.mod[0], GL_STREAM_DRAW);
	}
	const u64 t1 = t0 ? pandory_ns() : 0;

	set_uniforms(r, f);
	glViewport(0, 0, screen_width, screen_height);
	const bool full = base_scissor.x <= 0 && base_scissor.y <= 0 && base_scissor.x + base_scissor.w >= screen_width && base_scissor.y + base_scissor.h >= screen_height;
	const bool bg = f.clear_bg && full;
	float c[4] = { 0, 0, 0, 1 }, z = 0;
	if (bg)
	{
		const Vertex& v = r.verts.head()[0];
		for (int i = 0; i < 3; i++) c[i] = v.col[i] / 255.0f;
		if (r.global_param_op.head()->tsp.UseAlpha) c[3] = v.col[3] / 255.0f;
		/* two steps of the depth buffer behind the plane, so that what lies in it is in front whatever the rounding */
		const float* const k = r.global_param_op.head()->tileclip >> 27 & 1 ? uni.depth_near : uni.depth;
		const float zz = (v.z * k[0] + k[1] + 1) / 2;
		z = std::max(0.f, std::min(1.f, zz - 1.2e-7f));
	}
	glDisable(GL_SCISSOR_TEST);
	glDepthMask(GL_TRUE);
	glStencilMask(0xFF);
	glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
	glClearColor(c[0], c[1], c[2], c[3]);
	glClearDepthf(z);
	glClearStencil(bg ? 0x80 : 0);
	glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT | GL_STENCIL_BUFFER_BIT);

	glEnable(GL_SCISSOR_TEST);
	scissor(0);
	main_arrays();
	glActiveTexture(GL_TEXTURE0);
	glEnable(GL_DEPTH_TEST);
	if (mod)
	{
		glEnable(GL_STENCIL_TEST);
		glStencilFunc(GL_ALWAYS, 0x80, 0x80);
		glStencilOp(GL_KEEP, GL_KEEP, GL_REPLACE);
	}
	else glDisable(GL_STENCIL_TEST);
	st.tex = ~0u; st.clip = 0;
	st.prog = st.blend = st.cull = st.depth = st.zwrite = st.shadow = -1;
	stencil_marks = mod;
	shadow_all = getenv("PANDORY_SHADOW_ALL") != NULL;
	draw_list(f.op, bg ? 1 : 0, GL_TRIANGLE_STRIP);
	stencil_marks = false;
	if (mod) shadows(f);
	draw_list(f.pt, 0, GL_TRIANGLE_STRIP);
	if (f.sorted) glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, vbo_tris);
	draw_list(f.tr, 0, f.sorted ? GL_TRIANGLES : GL_TRIANGLE_STRIP);
	glDepthMask(GL_TRUE);
	if (t0)
	{
		const u64 t2 = pandory_ns();
		pprof.gl_upload += t1 - t0; pprof.gl_draw += t2 - t1; pprof.verts += r.verts.used();
	}
}
