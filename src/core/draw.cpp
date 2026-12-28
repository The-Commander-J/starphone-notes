#include "core/draw.h"

#include "core/entry.h"

#include <algorithm>
#include <cmath>

namespace Notes
{
	namespace
	{
		const Rgb kBlue{ 48, 128, 194 }, kOrange{ 234, 139, 44 }, kGreen{ 52, 150, 88 }, kPurple{ 140, 90, 190 }, kYellow{ 243, 198, 62 },
			kRed{ 214, 66, 44 }, kTeal{ 40, 150, 150 }, kGrey{ 110, 118, 128 };
		const Rgb kSelBg{ 38, 46, 58 }, kField{ 14, 18, 24 }, kButton{ 24, 30, 38 }, kWarn{ 235, 120, 110 };

		// the frame every page shares: header with the four-colour stripe, key help at the bottom where the phone
		// draws its own (8 % of its screen high, 1.5 % above the bottom; the phone's screen is ours plus its status bar)
		struct Geo
		{
			int   W = 0, H = 0;
			bool  wide = false;
			float s = 1;  // scale: 1 on a 737 pixel high landscape screen
			int   pad = 0;
			float hf = 0;  // header text size
			int   headerBottom = 0;
			int   promptTop = 0, promptH = 0;
			float pf = 0;
		};

		Geo G(int W, int H)
		{
			Geo g;
			g.W = W, g.H = H;
			g.wide = W > H;
			const float m = float(std::min(W, H));
			g.s = m / 737.0f;
			g.pad = int(m * 0.05f);
			g.hf = m * 0.075f;
			const int hy = int(float(H) * 0.018f);
			g.headerBottom = hy + int(g.hf * 1.22f) + std::max(3, H / 260) + int(18 * g.s);
			const float full = float(H) / 0.9235f;
			g.promptH = int(full * 0.08f);
			g.promptTop = H - g.promptH - int(full * 0.015f);
			g.pf = std::max(12.0f, full * 0.034f);
			return g;
		}

		void Header(Canvas& c, const Geo& g, const std::string& a_title, const std::string& a_right)
		{
			const int   hy = int(float(g.H) * 0.018f);
			const float cf = g.hf * 0.45f;
			const int   rw = a_right.empty() ? 0 : c.TextWidth(a_right, cf);
			c.Text(g.pad, hy, c.Fit(a_title, g.hf, g.W - 2 * g.pad - rw - (rw ? int(30 * g.s) : 0)), g.hf, kInk);
			if (!a_right.empty()) c.Text(g.W - g.pad - rw, hy + int(g.hf * 0.45f), a_right, cf, kDim);
			const int sy = hy + int(g.hf * 1.22f), sw = std::max(8, std::min(g.W, g.H) / 22);
			for (int i = 0; i < 4; ++i) c.Fill(g.pad + i * sw, sy, sw, std::max(3, g.H / 260), kStripe[i]);
		}

		void DrawPrompts(Canvas& c, const Geo& g, const Prompts& v, const std::string& a_left = "")
		{
			float pf = g.pf;
			auto  width = [&](float f) {
                int w = 0;
                for (const auto& [key, label] : v)
                    w += c.TextWidth(label, f) + c.TextWidth(key, f * 0.85f) + int(f * 0.8f) + int(f * 0.4f) + int(f * 1.1f);
                if (!a_left.empty()) w += c.TextWidth(a_left, f * 0.8f) + int(f);
                return w;
			};
			while (pf > 8.0f && width(pf) > g.W - 2 * g.pad) pf *= 0.94f;
			c.Fill(g.pad, g.promptTop, g.W - 2 * g.pad, 1, kLine);
			const int boxH = int(pf * 1.45f), by = g.promptTop + (g.promptH - boxH) / 2;
			int       x = g.W - g.pad;
			for (auto it = v.rbegin(); it != v.rend(); ++it) {
				x -= c.TextWidth(it->second, pf);
				c.Text(x, by + int(pf * 0.2f), it->second, pf, kInk);
				const int kw = c.TextWidth(it->first, pf * 0.85f) + int(pf * 0.8f);
				x -= kw + int(pf * 0.4f);
				c.Frame(x, by, kw, boxH, 2, kInk);
				c.Text(x + int(pf * 0.4f), by + int(pf * 0.28f), it->first, pf * 0.85f, kInk);
				PhoneMouse::AddPrompt(c.Targets(), it->first, x, by, kw, kw + int(pf * 0.4f) + c.TextWidth(it->second, pf), boxH);
				x -= int(pf * 1.1f);
			}
			if (!a_left.empty()) c.Text(g.pad, by + int(pf * 0.3f), c.Fit(a_left, pf * 0.8f, std::max(0, x - g.pad - int(pf))), pf * 0.8f, kDim);
		}

		// a drawn stand-in for the search and settings icons, for systems without the icon font
		bool ShapeIcon(Canvas& c, uint32_t a_cp, int a_cx, int a_cy, float a_px, Rgb a_col)
		{
			if (a_cp != 0xE721 && a_cp != 0xE713 && a_cp != 0xE735) return false;
			const float r = a_px * 0.5f;
			const int   n = int(std::ceil(r)) + 1;
			for (int dy = -n; dy <= n; ++dy)
				for (int dx = -n; dx <= n; ++dx) {
					const float x = float(dx) + 0.5f, y = float(dy) + 0.5f;
					float       d = 1e9f;  // distance outside the shape (negative inside)
					if (a_cp == 0xE735) {
						// a five-pointed star: the polygon's edges, inside test by the winding of its points
						float pts[10][2];
						for (int k = 0; k < 10; ++k) {
							const float ang = -1.5707963f + float(k) * 0.6283185f;
							const float rad = (k % 2 ? 0.4f : 0.95f) * r;
							pts[k][0] = std::cos(ang) * rad;
							pts[k][1] = std::sin(ang) * rad + 0.06f * r;
						}
						float dist = 1e9f;
						bool  inside = false;
						for (int k = 0, j = 9; k < 10; j = k++) {
							const float ax = pts[j][0], ay = pts[j][1], bx = pts[k][0], by = pts[k][1];
							const float vx = bx - ax, vy = by - ay;
							const float t = std::clamp(((x - ax) * vx + (y - ay) * vy) / (vx * vx + vy * vy), 0.0f, 1.0f);
							dist = std::min(dist, std::hypot(x - ax - t * vx, y - ay - t * vy));
							if ((ay > y) != (by > y) && x < ax + (y - ay) * vx / vy) inside = !inside;
						}
						d = inside ? -dist : dist;
					} else if (a_cp == 0xE721) {
						// a ring and a handle
						const float cx = -0.18f * r, cy = -0.18f * r;
						d = std::abs(std::hypot(x - cx, y - cy) - 0.52f * r) - 0.09f * r;
						const float ax = cx + 0.52f * r * 0.7071f, ay = cy + 0.52f * r * 0.7071f, bx = 0.9f * r, by = 0.9f * r;
						const float vx = bx - ax, vy = by - ay;
						const float t = std::clamp(((x - ax) * vx + (y - ay) * vy) / (vx * vx + vy * vy), 0.0f, 1.0f);
						d = std::min(d, std::hypot(x - ax - t * vx, y - ay - t * vy) - 0.12f * r);
					} else {
						// a gear: a ring with eight teeth
						const float rr = std::hypot(x, y);
						const float ang = std::atan2(y, x);
						const float step = 3.14159265f / 4;
						const float off = std::abs(std::remainder(ang, step)) * rr;  // distance from the nearest tooth's middle line
						const float body = std::max(0.3f * r - rr, rr - 0.66f * r);
						const float tooth = std::max({ off - 0.15f * r, rr - 0.92f * r, 0.5f * r - rr });
						d = std::min(body, tooth);
					}
					const float a = std::clamp(0.5f - d, 0.0f, 1.0f);
					if (a > 0) c.Fill(a_cx + dx, a_cy + dy, 1, 1, a_col, a);
				}
			return true;
		}

		void Sel(Canvas& c, const Geo& g, int x, int y, int w, int h)
		{
			c.Fill(x, y, w, h, kSelBg);
			c.Frame(x, y, w, h, std::max(3, int(4 * g.s)), kInk);
		}

		void DrawBadge(Canvas& c, int x, int y, int sz, const Badge& b, float a_alpha = 1.0f)
		{
			c.Fill(x, y, sz, sz, b.color, a_alpha);
			c.TextCentered(x + sz / 2, y + int(float(sz) * 0.2f), b.letter, float(sz) * 0.55f, kInk);
		}

		void Begin(Canvas& c) { c.VGradient(0, 0, c.W(), c.H(), kBgTop, kBgBottom); }

		// wrapped lines of a text; returns the y after them (a_maxLines < 0: no limit)
		int Para(Canvas& c, int x, int y, int w, const std::string& t, float f, Rgb col, int a_maxLines = 40)
		{
			// paragraphs ('\n') each wrapped on their own
			int left = a_maxLines;
			for (std::size_t ps = 0; ps <= t.size() && left > 0;) {
				std::size_t pe = t.find('\n', ps);
				if (pe == std::string::npos) pe = t.size();
				const auto lines = c.Wrap(t.substr(ps, pe - ps), f, w, left);
				for (auto& l : lines) {
					c.Text(x, y, l, f, col);
					y += int(f * 1.42f);
				}
				left -= std::max(1, int(lines.size()));
				if (lines.empty()) y += int(f * 1.42f);
				ps = pe + 1;
			}
			return y + int(f * 0.5f);
		}

		// a text field with a cursor: lines from WrapLines, scrolled so the cursor's line shows
		void FieldText(Canvas& c, int x, int y, int w, int h, const std::string& text, std::size_t cursor, bool a_cursor, float px,
			const std::string& a_hint = "")
		{
			const auto lines = WrapLines(c, text, px, w);
			const int  lh = int(px * 1.42f);
			const int  fit = std::max(1, h / lh);
			const int  cl = LineOf(lines, cursor);
			const int  top = std::max(0, cl - fit + 1);
			if (text.empty() && !a_hint.empty()) c.Text(x, y, a_hint, px, kDim);
			for (int i = top; i < int(lines.size()) && i < top + fit; ++i) {
				const Line& l = lines[std::size_t(i)];
				const int   ly = y + (i - top) * lh;
				c.Text(x, ly, text.substr(l.start, l.end - l.start), px, kInk);
				if (a_cursor && i == cl) {
					const int cx = x + c.TextWidth(text.substr(l.start, std::min(cursor, l.end) - l.start), px);
					c.Fill(cx + 1, ly - 2, std::max(2, int(px / 9)), int(px * 1.25f), kInk);
				}
			}
			if (top > 0) c.Fill(x + w + 4, y, 6, 6, kDim);
		}
	}

	Badge BadgeFor(int a_cat, const std::string& a_source, bool a_german)
	{
		if (a_source == kAutoMission) return { kOrange, "M" };
		if (a_source == kAutoPlace) return { kGreen, a_german ? "O" : "P" };
		if (a_source == kAutoLevel) return { kYellow, a_german ? "S" : "L" };
		if (a_source == kAutoPhoto) return { kRed, a_german ? "F" : "P" };
		switch (a_cat) {
		case kMission: return { kOrange, "M" };
		case kTrade: return { kTeal, a_german ? "H" : "T" };
		case kPlace: return { kPurple, a_german ? "O" : "P" };
		case kCrew: return { kGrey, "C" };
		case kTodo: return { kRed, "!" };
		default: return { kBlue, "N" };
		}
	}

	ListMetrics ListLayout(int a_w, int a_h)
	{
		const Geo   g = G(a_w, a_h);
		ListMetrics m;
		m.rowH = int(70 * g.s);
		m.headH = int(30 * g.s);
		const int tabs = int(56 * g.s);
		const int buttons = g.wide ? 0 : int(66 * g.s);
		const int listTop = g.headerBottom + tabs + buttons;
		m.areaH = std::max(m.rowH, g.promptTop - int(14 * g.s) - listTop);
		return m;
	}

	Image DrawList(const ListScene& v, int W, int H)
	{
		Canvas    c(W, H);
		const Geo g = G(W, H);
		Begin(c);
		Header(c, g, v.header, v.count);
		const float s = g.s;
		const int   listW = g.wide ? int(float(W) * 0.45f) : W - g.pad;
		int         y = g.headerBottom;

		// tabs, or the search field while searching
		if (!v.search.empty() || v.searchTyping) {
			const int fw = listW - g.pad, fh = int(44 * s);
			c.Fill(g.pad, y - int(6 * s), fw, fh, kField);
			c.Frame(g.pad, y - int(6 * s), fw, fh, v.searchTyping ? 3 : 1, v.searchTyping ? kInk : kLine);
			c.Target(kTargetSearch, g.pad, y - int(6 * s), fw, fh);
			FieldText(c, g.pad + int(12 * s), y + int(4 * s), fw - int(24 * s), int(30 * s), v.search, v.searchCursor, v.searchTyping, 20.0f * s);
		} else {
			// tabs with an icon are narrow, the others share the rest
			const int n = int(v.tabs.size()), iconW = int(64 * s);
			int       icons = 0;
			for (int i = 0; i < n; ++i) icons += i < int(v.tabIcons.size()) && v.tabIcons[std::size_t(i)] ? 1 : 0;
			const int textW = std::min((listW - g.pad - icons * iconW) / std::max(1, n - icons), (listW - g.pad - iconW) / 3);
			int       x = g.pad;
			for (int i = 0; i < n; ++i) {
				const uint32_t icon = i < int(v.tabIcons.size()) ? v.tabIcons[std::size_t(i)] : 0;
				const int      tw = icon ? iconW : textW;
				const Rgb      col = i == v.tab ? kInk : kDim;
				c.Target(kTargetTab + i, x, y - int(9 * s), tw, int(52 * s));
				if (i == v.bar) Sel(c, g, x + 2, y - int(9 * s), tw - 4, int(52 * s));
				if (!icon || !(c.Icon(icon, x + tw / 2, y + int(13 * s), 21.0f * s, col) || ShapeIcon(c, icon, x + tw / 2, y + int(13 * s), 24.0f * s, col)))
					c.TextCentered(x + tw / 2, y, c.Fit(v.tabs[std::size_t(i)], 21.0f * s, tw - 8), 21.0f * s, col);
				c.Fill(x + 4, y + int(34 * s), tw - 8, i == v.tab ? std::max(3, int(4 * s)) : 1, i == v.tab ? kInk : kLine);
				x += tw;
			}
		}
		y += int(56 * s);

		// buttons: beside the tabs (landscape) or under them (upright); icon buttons are square
		auto buttons = [&](int bx, int by, int bw, int bh) {
			const int n = int(v.buttons.size()), gap = int(12 * s);
			int       icons = 0;
			for (int i = 0; i < n; ++i) icons += i < int(v.buttonIcons.size()) && v.buttonIcons[std::size_t(i)] ? 1 : 0;
			const int texts = std::max(1, n - icons);
			const int tw = (bw - (n - 1) * gap - icons * bh) / texts;
			int       x = bx;
			for (int i = 0; i < n; ++i) {
				const uint32_t icon = i < int(v.buttonIcons.size()) ? v.buttonIcons[std::size_t(i)] : 0;
				const int      w = icon ? bh : tw;
				c.Target(kTargetBar + i, x, by, w, bh);
				if (v.bar == 4 + i) Sel(c, g, x, by, w, bh);
				else {
					c.Fill(x, by, w, bh, kButton);
					c.Frame(x, by, w, bh, 1, kLine);
				}
				if (!icon || !(c.Icon(icon, x + w / 2, by + bh / 2, 22.0f * s, kInk) || ShapeIcon(c, icon, x + w / 2, by + bh / 2, 24.0f * s, kInk)))
					c.TextCentered(x + w / 2, by + (bh - int(18 * s * 1.2f)) / 2, c.Fit(v.buttons[std::size_t(i)], 18.0f * s, w - 10), 18.0f * s, kInk);
				x += w + gap;
			}
		};
		if (!g.wide) {
			buttons(g.pad, y, W - 2 * g.pad, int(50 * s));
			y += int(66 * s);
		}

		// rows
		const ListMetrics m = ListLayout(W, H);
		const int         areaBottom = y + m.areaH;
		const int         bs = int(44 * s);
		int               ry = y;
		if (v.rows.empty()) Para(c, g.pad, ry + int(10 * s), listW - 2 * g.pad, v.empty, 20.0f * s, kDim);
		for (int i = std::max(0, v.top); i < int(v.rows.size()); ++i) {
			const ListRow& r = v.rows[std::size_t(i)];
			const int      h = r.heading ? m.headH : m.rowH;
			if (ry + h > areaBottom) break;
			if (r.heading) {
				c.Text(g.pad, ry + int(4 * s), r.title, 16.0f * s, kDim);
			} else {
				if (i == v.sel) Sel(c, g, g.pad - int(10 * s), ry - int(7 * s), listW - g.pad + int(10 * s), m.rowH - int(6 * s));
				c.Target(kTargetEntry + r.entry, g.pad - int(10 * s), ry - int(7 * s), listW - g.pad + int(10 * s), m.rowH);
				const float a = r.future ? 0.45f : 1.0f;
				DrawBadge(c, g.pad, ry + int(1 * s), bs, r.badge, a);
				const Rgb tc = r.future ? kDim : kInk;
				c.Text(g.pad + bs + int(16 * s), ry - int(2 * s), c.Fit(r.title, 23.0f * s, listW - g.pad - bs - int(60 * s)), 23.0f * s, tc);
				c.Text(g.pad + bs + int(16 * s), ry + int(29 * s), c.Fit(r.sub, 17.0f * s, listW - g.pad - bs - int(30 * s)), 17.0f * s, kDim);
				if (r.pinned) {
					const int sx = listW - int(18 * s), sy = ry + int(13 * s);
					if (!c.Icon(0xE735, sx, sy, 15.0f * s, kYellow)) ShapeIcon(c, 0xE735, sx, sy, 17.0f * s, kYellow);
				}
			}
			ry += h;
		}
		// more rows below / above
		const int mark = std::max(6, int(9 * s));
		if (v.top > 0) c.Fill(listW - mark / 2, y, mark, mark, kDim);
		{
			int total = 0;
			for (int i = std::max(0, v.top); i < int(v.rows.size()); ++i) total += v.rows[std::size_t(i)].heading ? m.headH : m.rowH;
			if (total > m.areaH) c.Fill(listW - mark / 2, areaBottom - mark, mark, mark, kDim);
		}

		// preview panel (landscape)
		if (g.wide) {
			const int px = listW + int(30 * s), pw = W - g.pad - px;
			const int bh = int(46 * s);
			buttons(px, g.headerBottom - int(10 * s), pw, bh);
			const int py = g.headerBottom + bh + int(4 * s), ph = g.promptTop - int(18 * s) - py;
			c.Fill(px, py, pw, ph, kPanel, 0.85f);
			c.Fill(px, py, std::max(3, int(4 * s)), ph, v.previewColor);
			int       yy = py + int(18 * s);
			const int iw = pw - int(48 * s), ix = px + int(24 * s);
			const int by = py + ph;
			if (!v.previewTitle.empty()) {
				c.Text(ix, yy, c.Fit(v.previewTitle, 27.0f * s, iw), 27.0f * s, kInk);
				yy += int(44 * s);
			}
			if (!v.previewMeta.empty()) {
				// all of it, broken at the "·" separators onto more lines when needed
				const float       mf = 17.0f * s;
				const std::string sep = "  \xC2\xB7  ";
				std::vector<std::string> parts;
				for (std::size_t ps = 0;;) {
					const std::size_t pe = v.previewMeta.find(sep, ps);
					parts.push_back(v.previewMeta.substr(ps, pe == std::string::npos ? std::string::npos : pe - ps));
					if (pe == std::string::npos) break;
					ps = pe + sep.size();
				}
				std::string line;
				int         lines = 0;
				for (const auto& part : parts) {
					const std::string next = line.empty() ? part : line + sep + part;
					if (!line.empty() && c.TextWidth(next, mf) > iw && lines < 2) {
						c.Text(ix, yy, line, mf, kDim);
						yy += int(mf * 1.45f);
						++lines;
						line = part;
					} else {
						line = next;
					}
				}
				c.Text(ix, yy, c.Fit(line, mf, iw), mf, kDim);
				yy += int(38 * s);
			}
			const float f = 20.0f * s;
			const int   maxLines = std::max(1, (by - int(16 * s) - yy) / int(f * 1.42f));
			c.Clip(0, by - int(8 * s));
			Para(c, ix, yy, iw, v.previewText, f, kInk, maxLines);
			c.NoClip();
		}
		DrawPrompts(c, g, v.prompts);
		return c.Take();
	}

	ReadMetrics ReadLayout(int W, int H)
	{
		const Geo   g = G(W, H);
		ReadMetrics m;
		m.px = 23.0f * g.s;
		if (g.wide) {
			const int mw = int(360 * g.s), tx = mw + int(50 * g.s);
			m.textW = W - g.pad - tx;
			m.lines = std::max(1, (g.promptTop - int(20 * g.s) - (g.headerBottom + int(4 * g.s))) / int(m.px * 1.42f));
		} else {
			m.textW = W - 2 * g.pad;
			const int metaH = int(4 * 30 * g.s) + int(60 * g.s);
			m.lines = std::max(1, (g.promptTop - int(20 * g.s) - (g.headerBottom + metaH)) / int(m.px * 1.42f));
		}
		return m;
	}

	Image DrawRead(const ReadScene& v, int W, int H)
	{
		Canvas    c(W, H);
		const Geo g = G(W, H);
		Begin(c);
		Header(c, g, v.header, v.headerRight);
		const float       s = g.s;
		const ReadMetrics rm = ReadLayout(W, H);
		int               y = g.headerBottom + int(4 * s);
		int               tx = g.pad, ty = y;
		if (g.wide) {
			const int mw = int(360 * s);
			for (const auto& [k, val] : v.meta) {
				c.Text(g.pad, y, k, 16.0f * s, kDim);
				c.Text(g.pad, y + int(22 * s), c.Fit(val, 20.0f * s, mw - g.pad), 20.0f * s, kInk);
				y += int(62 * s);
			}
			if (!v.note.empty()) {
				y = Para(c, g.pad, y, mw - g.pad, v.note, 17.0f * s, kWarn, 3);
			}
			y += int(6 * s);
			for (int i = 0; i < int(v.actions.size()); ++i) {
				if (i == v.action) Sel(c, g, g.pad - int(10 * s), y - int(8 * s), mw - g.pad + int(10 * s), int(46 * s));
				c.Target(kTargetAction + i, g.pad - int(10 * s), y - int(8 * s), mw - g.pad + int(10 * s), int(52 * s));
				const bool del = i + 1 == int(v.actions.size());
				c.Text(g.pad + int(4 * s), y, v.actions[std::size_t(i)], 21.0f * s, v.action < 0 ? kDim : del ? kWarn : kInk);
				y += int(52 * s);
			}
			c.Fill(mw + int(20 * s), g.headerBottom, 1, g.promptTop - int(20 * s) - g.headerBottom, kLine);
			c.Fill(mw + int(20 * s), g.headerBottom, std::max(3, int(4 * s)), int(60 * s), v.color);
			tx = mw + int(50 * s);
		} else {
			for (const auto& [k, val] : v.meta) {
				c.Text(g.pad, y, k, 18.0f * s, kDim);
				c.Text(W - g.pad - c.TextWidth(val, 18.0f * s), y, c.Fit(val, 18.0f * s, W / 2), 18.0f * s, kInk);
				y += int(30 * s);
			}
			y += int(20 * s);
			ty = y;
		}
		// the text, line by line from the scroll position
		const auto lines = WrapLines(c, v.text, rm.px, rm.textW);
		const int  lh = int(rm.px * 1.42f);
		const int  top = std::clamp(v.scroll, 0, std::max(0, int(lines.size()) - 1));
		for (int i = top; i < int(lines.size()) && i < top + rm.lines; ++i) {
			const Line& l = lines[std::size_t(i)];
			c.Text(tx, ty + (i - top) * lh, v.text.substr(l.start, l.end - l.start), rm.px, kInk);
		}
		const int mark = std::max(6, int(9 * s));
		if (top > 0) c.Fill(W - g.pad + mark, ty, mark, mark, kDim);
		if (top + rm.lines < int(lines.size())) c.Fill(W - g.pad + mark, ty + rm.lines * lh - mark, mark, mark, kDim);
		// upright: the actions as an overlay at the bottom while active
		if (!g.wide && v.action >= 0) {
			const int ah = int(52 * s) * int(v.actions.size()) + int(20 * s), ay = g.promptTop - ah - int(10 * s);
			c.Fill(0, ay, W, ah, kPanel, 0.95f);
			int yy = ay + int(14 * s);
			for (int i = 0; i < int(v.actions.size()); ++i) {
				if (i == v.action) Sel(c, g, g.pad - int(10 * s), yy - int(8 * s), W - 2 * g.pad + int(20 * s), int(46 * s));
				c.Target(kTargetAction + i, g.pad - int(10 * s), yy - int(8 * s), W - 2 * g.pad + int(20 * s), int(52 * s));
				c.Text(g.pad + int(4 * s), yy, v.actions[std::size_t(i)], 21.0f * s, i + 1 == int(v.actions.size()) ? kWarn : kInk);
				yy += int(52 * s);
			}
		}
		DrawPrompts(c, g, v.prompts);
		return c.Take();
	}

	EditMetrics EditLayout(int W, int H, bool a_osk)
	{
		const Geo   g = G(W, H);
		EditMetrics m;
		m.px = (a_osk ? 21.0f : 22.0f) * g.s;
		m.textW = W - 2 * g.pad - int(32 * g.s);
		m.titlePx = 21.0f * g.s;
		m.titleW = (g.wide ? int(float(W) * 0.5f) : W - 2 * g.pad) - int(24 * g.s);
		return m;
	}

	Image DrawEdit(const EditScene& v, int W, int H)
	{
		Canvas            c(W, H);
		const Geo         g = G(W, H);
		const float       s = g.s;
		const EditMetrics em = EditLayout(W, H, v.osk);
		Begin(c);
		Header(c, g, v.header, v.headerRight);
		int y = g.headerBottom - int(4 * s);

		auto button = [&](int x, int by, int w, int h, const std::string& t, bool sel) {
			if (sel) Sel(c, g, x, by, w, h);
			else {
				c.Fill(x, by, w, h, kButton);
				c.Frame(x, by, w, h, 1, kLine);
			}
			c.TextCentered(x + w / 2, by + (h - int(19 * s * 1.2f)) / 2, t, 19.0f * s, kInk);
		};

		if (v.osk && !v.cats.empty()) {
			// the categories in the header's right part (LB / RB change them)
			const float cf = 16.0f * s;
			const int   ch = int(34 * s), cgap = int(6 * s);
			int         total = 0;
			for (const auto& name : v.cats) total += c.TextWidth(name, cf) + int(18 * s) + cgap;
			const int titleW = c.TextWidth(v.header, g.hf) + int(30 * s);
			const int cy = int(float(H) * 0.018f) + int(g.hf * 0.3f);
			if (g.pad + titleW + total <= W - g.pad) {
				int x = W - g.pad - total + cgap;
				for (int i = 0; i < int(v.cats.size()); ++i) {
					const int  w = c.TextWidth(v.cats[std::size_t(i)], cf) + int(18 * s);
					const bool on = i == v.cat;
					if (on) c.Fill(x, cy, w, ch, kSelBg);
					c.Frame(x, cy, w, ch, on ? 2 : 1, on ? kInk : kLine);
					c.Text(x + int(9 * s), cy + int(7 * s), v.cats[std::size_t(i)], cf, on ? kInk : kDim);
					c.Target(kTargetCat + i, x, cy, w + cgap, ch);
					x += w + cgap;
				}
			} else {
				const std::string one = "\xE2\x80\xB9  " + v.cats[std::size_t(v.cat)] + "  \xE2\x80\xBA";
				const int         ow = c.TextWidth(one, 18.0f * s);
				c.Text(W - g.pad - ow, cy + int(6 * s), one, 18.0f * s, kInk);
				c.Target(kTargetCatLess, W - g.pad - ow, cy, ow / 2, ch);
				c.Target(kTargetCatMore, W - g.pad - ow / 2, cy, ow / 2 + g.pad / 2, ch);
			}
		}

		if (!v.osk) {
			// title and category
			const int tw = g.wide ? int(float(W) * 0.5f) : W - 2 * g.pad, fh = int(46 * s);
			c.Text(g.pad, y, v.titleLabel, 16.0f * s, kDim);
			const bool tsel = v.field == 0;
			c.Fill(g.pad, y + int(24 * s), tw, fh, kField);
			c.Frame(g.pad, y + int(24 * s), tw, fh, tsel ? std::max(3, int(4 * s)) : 1, tsel ? kInk : kLine);
			c.Target(kTargetField, g.pad, y, tw, int(24 * s) + fh);
			FieldText(c, g.pad + int(12 * s), y + int(34 * s), em.titleW, int(30 * s), v.title, v.typing && tsel ? v.cursor : v.title.size(),
				v.typing && tsel, em.titlePx);
			int cx0 = g.pad + tw + int(30 * s), cy = y;
			if (!g.wide) {
				cx0 = g.pad;
				cy = y + int(84 * s);
			}
			c.Text(cx0, cy, v.catLabel, 16.0f * s, kDim);
			int x = cx0;
			for (int i = 0; i < int(v.cats.size()); ++i) {
				const int  w = c.TextWidth(v.cats[std::size_t(i)], 18.0f * s) + int(22 * s);
				const bool on = i == v.cat;
				if (on) c.Fill(x, cy + int(24 * s), w, fh, kSelBg);
				c.Frame(x, cy + int(24 * s), w, fh, on ? (v.field == 0 ? std::max(3, int(4 * s)) : 2) : 1, on ? kInk : kLine);
				c.Text(x + int(11 * s), cy + int(36 * s), v.cats[std::size_t(i)], 18.0f * s, on ? kInk : kDim);
				c.Target(kTargetCat + i, x, cy + int(24 * s), w + int(8 * s), fh);
				x += w + int(8 * s);
			}
			y = (g.wide ? y : cy) + int(100 * s);
		}

		// the text field
		const int bx = g.pad, bw = W - 2 * g.pad;
		int       bh;
		if (v.osk) bh = int(130 * s);
		else bh = g.promptTop - int(76 * s) - y;
		const bool xsel = v.field == 2 || v.osk;
		if (!v.osk) c.Text(g.pad, y - int(24 * s), v.textLabel, 16.0f * s, kDim);
		c.Fill(bx, y, bw, bh, kField);
		c.Frame(bx, y, bw, bh, xsel ? std::max(3, int(4 * s)) : 1, xsel ? kInk : kLine);
		if (!v.osk) c.Target(kTargetField + 2, bx, y, bw, bh);
		const bool typingText = v.typing && (v.field == 2 || v.osk);
		const std::string& shown = v.osk && v.field == 0 ? v.title : v.text;
		FieldText(c, bx + int(16 * s), y + int(12 * s), em.textW, bh - int(24 * s) - (v.osk ? 0 : int(20 * s)), shown,
			typingText || (v.osk && v.typing) ? v.cursor : shown.size(), typingText || (v.osk && v.typing), em.px);
		if (v.osk && !v.fieldName.empty())
			c.Text(bx + bw - int(14 * s) - c.TextWidth(v.fieldName, 15.0f * s), y + int(8 * s), v.fieldName, 15.0f * s, kDim);
		if (!v.count.empty() && !v.osk) c.Text(bx + bw - int(16 * s) - c.TextWidth(v.count, 16.0f * s), y + bh - int(30 * s), v.count, 16.0f * s, kDim);
		y += bh;

		if (v.osk) {
			// the keyboard
			const auto& rows = v.keyboard.Rows();
			const int   gap = int(6 * s), cols = 12, kw = (W - 2 * g.pad - (cols - 1) * gap) / cols;
			int         ky = y + int(18 * s);
			const int   kh = (g.promptTop - int(16 * s) - ky - 4 * gap) / 5;
			for (int r = 0; r < int(rows.size()); ++r) {
				int x = g.pad;
				for (int k = 0; k < int(rows[std::size_t(r)].size()); ++k) {
					const Key& key = rows[std::size_t(r)][std::size_t(k)];
					const int  w = key.span * kw + (key.span - 1) * gap;
					const bool sel = r == v.keyboard.Row() && k == v.keyboard.Col();
					const bool special = key.kind != Key::kChar;
					c.Target(kTargetKey + r * 100 + k, x, ky, w + gap, kh + gap);
					const bool lit = key.kind == Key::kShift && v.keyboard.CurrentLayer() == Keyboard::kUpper;
					c.Fill(x, ky, w, kh, sel ? kSelBg : lit ? Rgb{ 60, 72, 90 } : special ? kButton : kPanel);
					if (sel) c.Frame(x, ky, w, kh, std::max(3, int(4 * s)), kInk);
					std::string label = key.text;
					if (key.kind == Key::kSpace) label = v.spaceLabel;
					if (key.kind == Key::kDone) label = v.doneLabel;
					const float tf = (label.size() > 3 ? 19.0f : 25.0f) * s;
					c.TextCentered(x + w / 2, ky + kh / 2 - int(tf * 0.62f), label, tf, kInk);
					x += w + gap;
				}
				ky += kh + gap;
			}
		} else {
			// write-mode line, or the buttons
			const int my = y + int(14 * s);
			if (v.typing) {
				c.Fill(g.pad, my + int(4 * s), int(16 * s), int(16 * s), v.statusWarn ? kYellow : kRed);
				c.Text(g.pad + int(26 * s), my, c.Fit(v.status, 18.0f * s, W - 2 * g.pad - int(26 * s)), 18.0f * s, kInk);
			} else {
				const int bw2 = int(200 * s), bh2 = int(44 * s);
				for (int i = 0; i < int(v.buttons.size()); ++i) {
					button(g.pad + i * (bw2 + int(14 * s)), my - int(4 * s), bw2, bh2, v.buttons[std::size_t(i)], v.field == 3 + i);
					c.Target(kTargetField + 3 + i, g.pad + i * (bw2 + int(14 * s)), my - int(4 * s), bw2, bh2);
				}
				if (!v.status.empty())
					c.Text(g.pad + 2 * (bw2 + int(14 * s)) + int(10 * s), my + int(6 * s), c.Fit(v.status, 17.0f * s, W - g.pad - (g.pad + 2 * (bw2 + int(14 * s)) + int(10 * s))), 17.0f * s, kDim);
			}
		}
		DrawPrompts(c, g, v.prompts, v.promptsLeft);
		return c.Take();
	}

	Image DrawSettings(const SettingsScene& v, int W, int H)
	{
		Canvas    c(W, H);
		const Geo g = G(W, H);
		const float s = g.s;
		Begin(c);
		Header(c, g, v.header, "");
		int       y = g.headerBottom + int(4 * s);
		const int rh = int(54 * s);
		const int fit = std::max(1, (g.promptTop - int(60 * s) - y) / rh);
		const int top = std::clamp(v.sel - fit + 1, 0, std::max(0, int(v.rows.size()) - fit));
		for (int i = top; i < int(v.rows.size()) && i < top + fit; ++i) {
			const auto& [label, value] = v.rows[std::size_t(i)];
			if (i == v.sel) Sel(c, g, g.pad - int(10 * s), y - int(9 * s), W - 2 * g.pad + int(20 * s), rh - int(6 * s));
			c.Target(kTargetSetting + i, g.pad - int(10 * s), y - int(9 * s), W - 2 * g.pad + int(20 * s), rh);
			c.Text(g.pad + int(4 * s), y, c.Fit(label, 22.0f * s, W / 2), 22.0f * s, kInk);
			if (!value.empty()) {
				const std::string vv = "\xE2\x80\xB9  " + value + "  \xE2\x80\xBA";  // ‹ value ›
				const int vw = c.TextWidth(vv, 21.0f * s), vx = W - g.pad - int(4 * s) - vw;
				c.Text(vx, y, vv, 21.0f * s, i == v.sel ? kInk : kDim);
				c.Target(kTargetLess + i, vx - int(14 * s), y - int(9 * s), vw / 2 + int(14 * s), rh);
				c.Target(kTargetMore + i, vx + vw / 2, y - int(9 * s), W - g.pad + int(10 * s) - vx - vw / 2, rh);
			}
			y += rh;
		}
		if (!v.note.empty()) Para(c, g.pad, g.promptTop - int(46 * s), W - 2 * g.pad, v.note, 16.0f * s, kDim, 2);
		DrawPrompts(c, g, v.prompts);
		return c.Take();
	}

	Image DrawMessage(const MessageScene& v, int W, int H)
	{
		Canvas    c(W, H);
		const Geo g = G(W, H);
		Begin(c);
		Header(c, g, v.header, "");
		int y = g.headerBottom + int(30 * g.s);
		c.Text(g.pad, y, c.Fit(v.title, 27.0f * g.s, W - 2 * g.pad), 27.0f * g.s, kInk);
		y += int(50 * g.s);
		Para(c, g.pad, y, W - 2 * g.pad, v.text, 21.0f * g.s, kDim, 12);
		DrawPrompts(c, g, v.prompts);
		return c.Take();
	}
}
