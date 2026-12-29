/*
 * Moonphaser SoC v1
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Randomized AXI4 scoreboard testbench for mp_mem_xbar_256 + mp_jtag_ddr_mux.
 * Exercises 4 concurrent masters, random bursts/strobes/latencies, DECERR,
 * SLVERR, per-port resets, write timeouts, JTAG traffic, and SoC reset halts.
 */

#include "Vmp_xbar_rand_top.h"
#include "verilated.h"
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <random>
#include <vector>

typedef unsigned char u8;
typedef unsigned int u32;
typedef unsigned long long u64;

#ifndef MAXO
#define MAXO 4
#endif
#ifndef TMOV
#define TMOV 32
#endif

static std::mt19937 rng;
static u32 R(u32 n) { return rng() % n; }
static bool P(int pct) { return (int)R(100) < pct; }

static Vmp_xbar_rand_top *t;
static u64 cyc = 0;
static int errs = 0;

#define FAIL(...) do { \
	if (errs < 25) { \
		printf("FAIL cyc=%llu ", cyc); \
		printf(__VA_ARGS__); \
		printf("\n"); \
	} \
	errs++; \
} while (0)

static const u32 MB = 1 << 16;
static const u32 PR = 0x2000;
static u8 mem[MB];
static u8 exp_[MB];
static bool kn[MB];

static bool errline(u32 a) { return ((a >> 5) % 23) == 7; }
static const int BW[4] = { 64, 16, 8, 16 };

struct WT {
	u32 id;
	u32 a;
	int len;
	bool bad;
	std::vector<u8> d;
	std::vector<bool> s;
	bool stalled;
	bool wdone;
};

struct RT_ {
	u32 id;
	u32 a;
	int len;
	bool bad;
	int bt;
	std::vector<u8> e;
	std::vector<bool> k;
};

struct Port {
	int n;
	bool awv, arv, wv, wl;
	WT cw;
	RT_ cr;
	std::deque<WT> wq;
	std::deque<WT> bq;
	std::deque<RT_> rq;
	int wbeat, gap, bcnt;
	int lock[256], rl[256];
	u64 nb, nr, nto;
	void clr() { awv = arv = wv = wl = false; }
};

static Port p[4];

struct Knob {
	int awp, arp, wp, brdy, rrdy, mrdy, mb, mr, rst, to, jt, hlt, bad, lat;
} K;

static void knobs(int mode) {
	int ps[5] = { 100, 80, 50, 20, 5 };
	K.awp  = ps[R(5)];
	K.arp  = ps[R(5)];
	K.wp   = ps[R(5)];
	K.brdy = ps[R(4)];
	K.rrdy = ps[R(5)];
	K.mrdy = ps[R(4)];
	K.mb   = ps[R(4)];
	K.mr   = ps[R(4)];
	K.lat  = (mode & 32) ? (R(2) ? 300 : 60) : (int)(R(3) * R(20));
	K.rst  = (mode & 1)  ? (int)(R(3) * 4) : 0;
	K.to   = (mode & 2)  ? (int)(R(3) * 2) : 0;
	K.jt   = (mode & 4)  ? (int)(R(3) * 15) : 0;
	K.hlt  = (mode & 8)  ? (int)R(2) : 0;
	K.bad  = (int)(R(3) * 8);
}

struct MW {
	u32 a;
	int len;
	u32 id;
	std::vector<u8> d;
	std::vector<bool> s;
	bool fin;
	int lat;
	bool jt;
};

struct MR {
	u32 a;
	int len;
	u32 id;
	int bt;
	int lat;
	std::vector<u8> d;
};

static std::deque<MW> mw;
static std::deque<MR> mr;
static int mwo = 0;

static int js = 0;
static u32 ja = 0;
static u8 jd[32];
static bool jrd = false;
static int maxw = 0, maxr = 0;
static u64 st_dec = 0, st_err = 0, st_rst = 0, st_hlt = 0, st_j = 0;
static bool irst[4];
static int irc[4];
static bool halting = false;
static int hc = 0;

static void unk(WT &w) {
	if (w.bad)
		return;
	for (size_t i = 0; i < w.d.size(); i++)
		if (w.s[i])
			kn[w.a + i] = false;
}

static void drop(int i) {
	Port &q = p[i];
	for (auto &w : q.wq) unk(w);
	for (auto &w : q.bq) unk(w);
	q.wq.clear();
	q.bq.clear();
	q.rq.clear();
	q.clr();
	memset(q.lock, 0, sizeof q.lock);
	memset(q.rl, 0, sizeof q.rl);
	q.wbeat = 0;
	q.gap = 0;
}

static u64 A36(u32 a, bool bad) {
	return (bad ? 0x040000000ull : 0x080000000ull) + a;
}

static u64 aw_a(int i) {
	return A36(p[i].cw.a, p[i].cw.bad);
}

static bool lk(Port &q, u32 a, int n, bool rd) {
	for (u32 l = (a & (PR - 1)) / 64; l <= ((a & (PR - 1)) + n - 1) / 64; l++) {
		if (q.lock[l])
			return true;
		if (!rd && q.rl[l])
			return true;
	}
	return false;
}

static void lkadd(Port &q, u32 a, int n, bool rd, int v) {
	for (u32 l = (a & (PR - 1)) / 64; l <= ((a & (PR - 1)) + n - 1) / 64; l++)
		(rd ? q.rl : q.lock)[l] += v;
}

static bool newaddr(int i, u32 &a, int &len, bool rd) {
	Port &q = p[i];
	int mx = (i == 0) ? 4 : 16;
	len = R(3) ? (int)R(mx) : 0;
	if (i == 1 && R(2))
		len = 3;
	u32 sz = (u32)(len + 1) * (u32)BW[i];
	a = (u32)i * PR + (R(PR / BW[i]) * (u32)BW[i]);
	if ((a & (PR - 1)) + sz > PR)
		return false;
	if ((a >> 12) != ((a + sz - 1) >> 12))
		return false;
	return !lk(q, a, (int)sz, rd);
}

static void drive() {
#define D(n) \
	t->s##n##_awvalid = p[n].awv; \
	t->s##n##_awid    = p[n].cw.id; \
	t->s##n##_awaddr  = aw_a(n); \
	t->s##n##_awlen   = p[n].cw.len; \
	t->s##n##_arvalid = p[n].arv; \
	t->s##n##_arid    = p[n].cr.id; \
	t->s##n##_araddr  = A36(p[n].cr.a, p[n].cr.bad); \
	t->s##n##_arlen   = p[n].cr.len; \
	t->s##n##_wvalid  = p[n].wv; \
	t->s##n##_wlast   = p[n].wl;
	D(0) D(1) D(2) D(3)
#undef D
	for (int i = 0; i < 4; i++) {
		if (p[i].wv) {
			WT &w = p[i].wq.front();
			u8 *d = &w.d[(size_t)p[i].wbeat * (size_t)BW[i]];
			u64 s = 0;
			for (int b = 0; b < BW[i]; b++)
				if (w.s[(size_t)p[i].wbeat * (size_t)BW[i] + (size_t)b])
					s |= 1ull << b;
			if (i == 0) { memcpy(t->s0_wdata.data(), d, 64); t->s0_wstrb = s; }
			if (i == 1) { memcpy(t->s1_wdata.data(), d, 16); t->s1_wstrb = (u32)s; }
			if (i == 2) { memcpy(&t->s2_wdata, d, 8);        t->s2_wstrb = (u8)s; }
			if (i == 3) { memcpy(t->s3_wdata.data(), d, 16); t->s3_wstrb = (u32)s; }
		}
	}
	t->s0_in_rst = irst[0];
	t->s2_in_rst = irst[2];
	t->s3_in_rst = irst[3];
}

int main(int argc, char **argv) {
	int seed = (argc > 1) ? atoi(argv[1]) : 1;
	long N   = (argc > 2) ? atol(argv[2]) : 40000;
	int mode = (argc > 3) ? atoi(argv[3]) : 63;

	rng.seed((u32)seed);
	t = new Vmp_xbar_rand_top;
	for (u32 i = 0; i < MB; i++) {
		mem[i] = exp_[i] = (u8)rng();
		kn[i] = true;
	}
	for (int i = 0; i < 4; i++) {
		p[i].n = i;
		memset(p[i].lock, 0, sizeof p[i].lock);
		memset(p[i].rl, 0, sizeof p[i].rl);
		p[i].clr();
		p[i].wbeat = p[i].gap = p[i].bcnt = 0;
		p[i].nb = p[i].nr = p[i].nto = 0;
		irst[i] = false;
		irc[i] = 0;
		p[i].cw.id = p[i].cw.a = 0;
		p[i].cw.len = 0;
		p[i].cw.bad = false;
		p[i].cr.id = p[i].cr.a = 0;
		p[i].cr.len = 0;
		p[i].cr.bad = false;
	}

	t->rst_n = 0;
	t->soc_rst_req = 0;
	for (int i = 0; i < 5; i++) {
		t->clk = 0; t->eval();
		t->clk = 1; t->eval();
	}
	t->rst_n = 1;
	knobs(mode);

	u64 last = 0, mact = 0;
	bool pawv = false, parv = false, pwv = false, pwl = false, stop = false;
	u32 pawa = 0, para = 0, pws = 0;
	u32 pwd[8] = { 0 };
	bool ps_bv[4] = { 0 }, ps_rv[4] = { 0 };
	u32 ps_b[4] = { 0 }, ps_r[4] = { 0 };

	for (cyc = 0; cyc < (u64)N + 20000; cyc++) {
		if (cyc == (u64)N) {
			stop = true;
			K.brdy = K.rrdy = K.mrdy = K.mb = K.mr = K.wp = 100;
			K.to = K.rst = K.jt = K.hlt = 0;
		}
		if (!stop && cyc % 400 == 0)
			knobs(mode);

		t->s0_bready = P(K.brdy); t->s1_bready = P(K.brdy);
		t->s2_bready = P(K.brdy); t->s3_bready = P(K.brdy);
		t->s0_rready = P(K.rrdy); t->s1_rready = P(K.rrdy);
		t->s2_rready = P(K.rrdy); t->s3_rready = P(K.rrdy);
		t->m_awready = P(K.mrdy) && mw.size() < 20;
		t->m_wready  = P(K.mrdy);
		t->m_arready = P(K.mrdy) && mr.size() < 20;

		drive();
		t->clk = 0;
		t->eval();

		bool srn = t->soc_rst_n;
		if (pawv && (!t->m_awvalid || t->m_awaddr != pawa))
			FAIL("m_aw drop");
		if (parv && (!t->m_arvalid || t->m_araddr != para))
			FAIL("m_ar drop");
		if (pwv && (!t->m_wvalid || memcmp(pwd, t->m_wdata.data(), 32) ||
		            pws != t->m_wstrb || pwl != t->m_wlast))
			FAIL("m_w drop/changed v=%d", t->m_wvalid);

		pawv = t->m_awvalid && !t->m_awready; pawa = t->m_awaddr;
		parv = t->m_arvalid && !t->m_arready; para = t->m_araddr;
		pwv  = t->m_wvalid  && !t->m_wready;
		memcpy(pwd, t->m_wdata.data(), 32);
		pws = t->m_wstrb;
		pwl = t->m_wlast;

		bool awh = t->m_awvalid && t->m_awready;
		bool arh = t->m_arvalid && t->m_arready;
		bool wh  = t->m_wvalid  && t->m_wready;
		bool bh  = t->m_bvalid  && t->m_bready;
		bool rh  = t->m_rvalid  && t->m_rready;

		bool sawh[4], sarh[4], swh[4], sbv[4], srv[4], sbr[4], srr[4], srl[4];
		u32 bid[4], brs[4], rid[4], rrs[4];
		u8 rdat[4][64];
#define S(n) \
		sawh[n] = t->s##n##_awvalid && t->s##n##_awready; \
		sarh[n] = t->s##n##_arvalid && t->s##n##_arready; \
		swh[n]  = t->s##n##_wvalid  && t->s##n##_wready; \
		sbv[n]  = t->s##n##_bvalid; \
		srv[n]  = t->s##n##_rvalid; \
		sbr[n]  = t->s##n##_bready; \
		srr[n]  = t->s##n##_rready; \
		srl[n]  = t->s##n##_rlast; \
		bid[n]  = t->s##n##_bid; \
		brs[n]  = t->s##n##_bresp; \
		rid[n]  = t->s##n##_rid; \
		rrs[n]  = t->s##n##_rresp;
		S(0) S(1) S(2) S(3)
#undef S
		memcpy(rdat[0], t->s0_rdata.data(), 64);
		memcpy(rdat[1], t->s1_rdata.data(), 16);
		memcpy(rdat[2], &t->s2_rdata, 8);
		memcpy(rdat[3], t->s3_rdata.data(), 16);

		bool jawh = t->j_awvalid && t->j_awready;
		bool jwh  = t->j_wvalid  && t->j_wready;
		bool jbh  = t->j_bvalid  && t->j_bready;
		bool jarh = t->j_arvalid && t->j_arready;
		bool jrh  = t->j_rvalid  && t->j_rready;
		u32 jbr = t->j_bresp, jrr = t->j_rresp;
		u8 jrdat[32];
		memcpy(jrdat, t->j_rdata.data(), 32);

		MW nw;
		MR nr;
		if (awh) {
			nw.a   = t->m_awaddr;
			nw.len = t->m_awlen;
			nw.id  = t->m_awid;
			nw.fin = false;
			nw.lat = K.lat ? (int)R((u32)K.lat) : 0;
			nw.jt  = (t->m_awid == 9);
			if ((nw.a >> 12) != ((nw.a + (u32)(nw.len + 1) * 32 - 1) >> 12))
				FAIL("4K cross");
		}
		if (arh) {
			nr.a   = t->m_araddr;
			nr.len = t->m_arlen;
			nr.id  = t->m_arid;
			nr.bt  = 0;
			nr.lat = K.lat ? (int)R((u32)K.lat) : 0;
			nr.d.assign(mem + nr.a, mem + nr.a + (size_t)(nr.len + 1) * 32);
		}
		u8 wdd[32];
		memcpy(wdd, t->m_wdata.data(), 32);
		u32 wss = t->m_wstrb;
		bool wll = t->m_wlast;

		t->clk = 1;
		t->eval();

		if (bh) {
			MW &w = mw.front();
			for (size_t i = 0; i < w.d.size(); i++)
				if (w.s[i])
					mem[w.a + i] = w.d[i];
			mw.pop_front();
			mwo--;
			t->m_bvalid = 0;
		}
		if (wh) {
			if (mwo >= (int)mw.size() || mwo < 0) {
				FAIL("W without AW");
			} else {
				MW &w = mw[(size_t)mwo];
				w.d.insert(w.d.end(), wdd, wdd + 32);
				for (int b = 0; b < 32; b++)
					w.s.push_back((wss >> b) & 1);
				bool l = ((int)w.d.size() == (w.len + 1) * 32);
				if (l != wll)
					FAIL("WLAST mismatch beats=%zu len=%d wlast=%d", w.d.size() / 32, w.len, wll);
				if (l || wll) {
					w.fin = true;
					mwo++;
				}
			}
		}
		if (awh)
			mw.push_back(nw);
		for (auto &w : mw)
			if (w.fin && w.lat)
				w.lat--;
		if ((int)mw.size() > maxw) maxw = (int)mw.size();
		if ((int)mw.size() > MAXO) FAIL("w inflight %zu", mw.size());
		if (!t->m_bvalid && !mw.empty() && mw.front().fin && mw.front().lat == 0 && P(K.mb)) {
			t->m_bvalid = 1;
			t->m_bid    = mw.front().id;
			t->m_bresp  = errline(mw.front().a) ? 2 : 0;
		}

		if (rh) {
			MR &r = mr.front();
			if (r.bt == r.len)
				mr.pop_front();
			else
				r.bt++;
			t->m_rvalid = 0;
		}
		if (arh)
			mr.push_back(nr);
		if ((int)mr.size() > maxr) maxr = (int)mr.size();
		if ((int)mr.size() > MAXO) FAIL("r inflight");
		for (auto &r : mr)
			if (r.lat)
				r.lat--;
		if (!t->m_rvalid && !mr.empty() && mr.front().lat == 0 && P(K.mr)) {
			MR &r = mr.front();
			t->m_rvalid = 1;
			t->m_rid    = r.id;
			t->m_rlast  = (r.bt == r.len);
			t->m_rresp  = errline(r.a + (u32)r.bt * 32) ? 2 : 0;
			memcpy(t->m_rdata.data(), &r.d[(size_t)r.bt * 32], 32);
		} else if (!t->m_rvalid) {
			for (int i = 0; i < 8; i++) t->m_rdata[i] = 0xBADBAD00u;
			t->m_rlast = R(2);
			t->m_rresp = R(4);
		}
		if (awh || arh || wh || bh || rh)
			mact = cyc;

		bool srn2 = t->soc_rst_n;
		if (!srn2) {
			if (srn) st_hlt++;
			for (int i = 0; i < 4; i++)
				drop(i);
		}
		for (int i = 0; i < 4; i++) {
			Port &q = p[i];
			if (!srn2 || !srn) {
				ps_bv[i] = ps_rv[i] = false;
				continue;
			}
			if (irst[i]) {
				if (--irc[i] <= 0) irst[i] = false;
				ps_bv[i] = ps_rv[i] = false;
				continue;
			}
			u32 bs = (bid[i] << 2) | brs[i];
			u32 rs = rid[i] * 4 + rrs[i] + (u32)srl[i] * 4096;
			for (int b = 0; b < BW[i]; b++)
				rs = rs * 31 + rdat[i][b];
			if (ps_bv[i] && (!sbv[i] || bs != ps_b[i]))
				FAIL("s%d B changed", i);
			if (ps_rv[i] && (!srv[i] || rs != ps_r[i]))
				FAIL("s%d R changed", i);
			ps_bv[i] = sbv[i] && !sbr[i]; ps_b[i] = bs;
			ps_rv[i] = srv[i] && !srr[i]; ps_r[i] = rs;

			if (sawh[i]) { q.awv = false; q.wq.push_back(q.cw); }
			if (swh[i]) {
				last = cyc;
				WT &w = q.wq.front();
				q.wv = false;
				q.wbeat++;
				q.gap = 0;
				if (q.wbeat == w.len + 1) {
					w.wdone = true;
					q.bq.push_back(w);
					q.wq.pop_front();
					q.wbeat = 0;
				}
			}
			if (sbv[i] && sbr[i]) {
				last = cyc;
				q.nb++;
				if (q.bq.empty()) {
					FAIL("s%d B with none (id=%x resp=%d)", i, bid[i], brs[i]);
				} else {
					WT w = q.bq.front();
					q.bq.pop_front();
					if (w.id != bid[i])
						FAIL("s%d BID %x exp %x", i, bid[i], w.id);
					u32 er = w.bad ? 3u : (errline(w.a & ~31u) ? 2u : 0u);
					if (w.bad) st_dec++;
					if (!w.bad && er) st_err++;
					bool to = false;
					if (brs[i] != er) {
						if (brs[i] == 2 && w.stalled) to = true;
						else FAIL("s%d BRESP %d exp %d a=%x stalled=%d", i, brs[i], er, w.a, w.stalled);
					}
					if (brs[i] == 2 && w.stalled) to = true;
					if (to) q.nto++;
					if (!w.bad) {
						for (size_t b = 0; b < w.d.size(); b++) {
							if (w.s[b]) {
								if (to) kn[w.a + b] = false;
								else { exp_[w.a + b] = w.d[b]; kn[w.a + b] = true; }
							}
						}
						lkadd(q, w.a, (int)w.d.size(), false, -1);
					}
				}
			}
			if (sarh[i]) {
				q.arv = false;
				RT_ &r = q.cr;
				int sz = (r.len + 1) * BW[i];
				r.bt = 0;
				r.e.assign(exp_ + r.a, exp_ + r.a + sz);
				r.k.assign(kn + r.a, kn + r.a + sz);
				q.rq.push_back(r);
			}
			if (srv[i] && srr[i]) {
				last = cyc;
				if (q.rq.empty()) {
					FAIL("s%d R with none id=%x", i, rid[i]);
				} else {
					RT_ &r = q.rq.front();
					if (rid[i] != r.id)
						FAIL("s%d RID %x exp %x", i, rid[i], r.id);
					if (srl[i] != (r.bt == r.len))
						FAIL("s%d RLAST bt=%d len=%d", i, r.bt, r.len);
					u32 ba = r.a + (u32)r.bt * (u32)BW[i];
					u32 er = r.bad ? 3u : ((errline(ba) || (i == 0 && errline(ba + 32))) ? 2u : 0u);
					if (rrs[i] != er)
						FAIL("s%d RRESP %d exp %d", i, rrs[i], er);
					if (!r.bad) {
						for (int b = 0; b < BW[i]; b++) {
							if (r.k[(size_t)r.bt * (size_t)BW[i] + (size_t)b] &&
							    rdat[i][b] != r.e[(size_t)r.bt * (size_t)BW[i] + (size_t)b]) {
								FAIL("s%d RDATA a=%x bt=%d b=%d %02x exp %02x",
								     i, r.a, r.bt, b, rdat[i][b],
								     r.e[(size_t)r.bt * (size_t)BW[i] + (size_t)b]);
								break;
							}
						}
					}
					if (r.bt++ == r.len) {
						if (!r.bad) lkadd(q, r.a, (r.len + 1) * BW[i], true, -1);
						q.nr++;
						q.rq.pop_front();
					}
				}
			}

			if (!stop && !q.awv &&
			    (int)(q.wq.size() + q.bq.size()) < (i == 1 ? 1 + ((mode >> 4) & 1) * 5 : 6) &&
			    P(K.awp)) {
				u32 a;
				int len;
				bool bad = P(K.bad);
				if (newaddr(i, a, len, false)) {
					WT w;
					w.id = R(i == 0 ? 2 : (i == 1 ? 256 : 16));
					w.a = a;
					w.len = len;
					w.bad = bad;
					w.stalled = false;
					w.wdone = false;
					int sz = (len + 1) * BW[i];
					w.d.resize((size_t)sz);
					w.s.resize((size_t)sz);
					int sm = (int)R(3);
					for (int b = 0; b < sz; b++) {
						w.d[(size_t)b] = (u8)rng();
						w.s[(size_t)b] = sm ? true : (R(2) != 0);
					}
					if (!bad) lkadd(q, a, sz, false, 1);
					q.cw = w;
					q.awv = true;
				}
			}
			if (!stop && !q.arv && q.rq.size() < 6 && P(K.arp)) {
				u32 a;
				int len;
				bool bad = P(K.bad);
				if (newaddr(i, a, len, true)) {
					q.cr.id = R(i == 0 ? 2 : (i == 1 ? 256 : 16));
					q.cr.a = a;
					q.cr.len = len;
					q.cr.bad = bad;
					if (!bad) lkadd(q, a, (len + 1) * BW[i], true, 1);
					q.arv = true;
				}
			}
			if (!q.wv && !q.wq.empty()) {
				if (q.gap > 0) {
					q.gap--;
				} else if (q.gap == 0 && K.to && P(K.to)) {
					q.gap = TMOV + (int)R(3 * TMOV);
					q.wq.front().stalled = true;
				} else if (P(K.wp) || (!(mode & 2) && ++q.bcnt > TMOV / 4)) {
					q.wv = true;
					q.bcnt = 0;
					q.wl = (q.wbeat == q.wq.front().len);
				} else if (mode & 2) {
					q.wq.front().stalled = true;
				}
			}
			if (i != 1 && K.rst && R(1000) < (u32)K.rst) {
				st_rst++;
				if (q.awv) { WT w = q.cw; unk(w); }
				drop(i);
				irst[i] = true;
				irc[i] = R(3) ? (1 + (int)R(3)) : (1 + (int)R(64));
			}
		}
		if (!srn2)
			for (int i = 0; i < 4; i++)
				if (irst[i] && --irc[i] <= 0)
					irst[i] = false;

		if (js == 0 && K.jt && !stop && R(1000) < (u32)K.jt * 4) {
			ja = 0xC000 + R(64) * 32;
			jrd = (R(2) != 0);
			st_j++;
			if (!jrd) {
				for (int b = 0; b < 32; b++) jd[b] = (u8)rng();
				t->j_awvalid = 1; t->j_awid = 9; t->j_awaddr = ja; t->j_awlen = 0;
				t->j_wvalid = 1; t->j_wlast = 1; t->j_wstrb = ~0u;
				memcpy(t->j_wdata.data(), jd, 32);
				t->j_bready = 1;
				js = 1;
			} else {
				t->j_arvalid = 1; t->j_arid = 9; t->j_araddr = ja; t->j_arlen = 0;
				t->j_rready = 1;
				js = 2;
			}
		} else if (js == 1) {
			if (jawh) t->j_awvalid = 0;
			if (jwh)  t->j_wvalid  = 0;
			if (jbh) {
				if (t->j_awvalid || t->j_wvalid) FAIL("j B early");
				if (jbr != (errline(ja) ? 2u : 0u)) FAIL("j bresp %d", jbr);
				memcpy(exp_ + ja, jd, 32);
				js = 0;
				t->j_bready = 0;
			}
		} else if (js == 2) {
			if (jarh) t->j_arvalid = 0;
			if (jrh) {
				if (memcmp(jrdat, exp_ + ja, 32)) FAIL("j rdata");
				if (jrr != (errline(ja) ? 2u : 0u)) FAIL("j rresp");
				js = 0;
				t->j_rready = 0;
			}
		}

		if (K.hlt && !halting && !stop && R(1000) < 3) {
			halting = true;
			hc = 1 + (int)R(R(2) ? 6 : 300);
			t->soc_rst_req = 1;
		} else if (halting && --hc <= 0) {
			halting = false;
			t->soc_rst_req = 0;
		}

		bool pend = (js != 0);
		for (int i = 0; i < 4; i++)
			pend |= !p[i].wq.empty() || !p[i].bq.empty() || !p[i].rq.empty() || p[i].awv || p[i].arv;
		if (!pend) last = cyc;
		if (cyc - last > 6000 && cyc - mact > 3000) {
			FAIL("HANG dbg=%08x mw=%zu mr=%zu js=%d", t->dbg, mw.size(), mr.size(), js);
			break;
		}
		if (errs > 25) break;
		if (stop && !pend && cyc > (u64)N + 500) break;
	}

	if ((t->dbg >> 21) != 0 || !mw.empty() || !mr.empty())
		FAIL("not idle dbg=%08x", t->dbg);

	printf("%s seed=%d mode=%d MAX=%d cyc=%llu B=%llu/%llu/%llu/%llu R=%llu/%llu/%llu/%llu to=%llu/%llu/%llu/%llu dec=%llu err=%llu rst=%llu hlt=%llu j=%llu pk=%d/%d\n",
	       errs ? "FAIL" : "PASS", seed, mode, MAXO, cyc,
	       p[0].nb, p[1].nb, p[2].nb, p[3].nb,
	       p[0].nr, p[1].nr, p[2].nr, p[3].nr,
	       p[0].nto, p[1].nto, p[2].nto, p[3].nto,
	       st_dec, st_err, st_rst, st_hlt, st_j, maxw, maxr);
	delete t;
	return errs ? 1 : 0;
}
