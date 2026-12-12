#!/usr/bin/env python3
"""Generates headless benchmark pages for Solar's WptTest into the directory given (tools/perfheadless.py puts them in build/perfbench)."""
import os, random, sys
OUT = sys.argv[1]
os.makedirs(OUT, exist_ok=True)
R = random.Random(1234)
WORDS = "the of and video music live official new best how to watch channel subscribe like comment share playlist mix remix trailer review game news world top hits 2026 full episode part".split()
def words(n): return " ".join(R.choice(WORDS) for _ in range(n))

HARNESS = '<script src="/resources/testharness.js"></script><script src="/resources/testharnessreport.js"></script>\n'
TIMER = r"""
const now = () => performance.now();
const results = [];
const bench = (name, fn, runs) => { runs = runs || 1; const s = []; for (let r = 0; r < runs; r++) { const t0 = now(); fn(r); s.push(now() - t0); } s.sort((a, b) => a - b); const m = s[Math.floor(s.length / 2)]; console.log('BENCH ' + name + ' ' + m.toFixed(2)); results.push([name, m]); };
"""

# ---------- A YouTube-like page, heavier than tests/perf/yt.js ----------
comps = ["ytd-app","ytd-masthead","ytd-searchbox","ytd-topbar-menu-button-renderer","ytd-guide-renderer","ytd-guide-entry-renderer","ytd-watch-flexy","ytd-player","ytd-watch-metadata","ytd-video-owner-renderer","ytd-subscribe-button-renderer","ytd-menu-renderer","ytd-button-renderer","ytd-toggle-button-renderer","ytd-text-inline-expander","ytd-comments","ytd-comments-header-renderer","ytd-comment-thread-renderer","ytd-comment-view-model","ytd-comment-engagement-bar","ytd-comment-replies-renderer","ytd-item-section-renderer","ytd-watch-next-secondary-results-renderer","ytd-compact-video-renderer","ytd-thumbnail","ytd-thumbnail-overlay-time-status-renderer","ytd-thumbnail-overlay-now-playing-renderer","ytd-channel-name","ytd-badge-supported-renderer","ytd-video-meta-block","yt-formatted-string","yt-icon","yt-img-shadow","yt-chip-cloud-renderer","yt-chip-cloud-chip-renderer","tp-yt-paper-button","tp-yt-paper-tooltip","tp-yt-iron-dropdown","yt-touch-feedback-shape","yt-button-shape"]
props = ["display:flex","display:block","display:none","display:inline-block","flex-direction:column","align-items:center","justify-content:space-between","margin:0","padding:0 8px","padding:12px","margin-top:4px","margin-right:8px","font-size:1.4rem","font-size:12px","line-height:2rem","font-weight:500","color:var(--yt-spec-text-primary)","color:var(--yt-spec-text-secondary)","background-color:var(--yt-spec-base-background)","background:var(--yt-spec-badge-chip-background)","border-radius:var(--yt-radius,8px)","border-bottom:1px solid var(--yt-spec-10-percent-layer)","overflow:hidden","text-overflow:ellipsis","white-space:nowrap","position:relative","position:absolute","top:0","left:0","right:0","bottom:0","width:100%","height:100%","min-width:0","max-width:var(--ytd-watch-flexy-max-player-width,1280px)","flex:1 1 0.000000001px","flex:none","gap:8px","cursor:pointer","opacity:0.6","transition:opacity .2s cubic-bezier(.05,0,0,1)","transform:translateZ(0)","z-index:1","box-sizing:border-box","-webkit-line-clamp:2","max-height:4rem","word-break:break-word","fill:currentColor","stroke:none","vertical-align:middle","letter-spacing:0.01em","--yt-icon-width:24px","--yt-icon-height:24px","width:var(--yt-icon-width)","height:var(--yt-icon-height)"]
def gen_css(nrules):
    out = [":root{" + ";".join("--yt-spec-%s-%d:#%06x" % (R.choice(["text","base","brand","call","icon","badge","static","overlay","touch","menu"]), i, R.randrange(1 << 24)) for i in range(400)) +
           ";--yt-spec-text-primary:#0f0f0f;--yt-spec-text-secondary:#606060;--yt-spec-base-background:#fff;--yt-spec-badge-chip-background:rgba(0,0,0,.05);--yt-spec-10-percent-layer:rgba(0,0,0,.1);--yt-radius:12px}"]
    out.append("html{font:14px/1.4 Roboto,Arial,sans-serif}body{margin:0}" + ",".join(comps) + "{display:block}yt-formatted-string,yt-icon,ytd-channel-name{display:inline-block}[hidden]{display:none!important}")
    for i in range(nrules):
        c = R.choice(comps); k = R.randrange(9)
        cls = "style-scope"
        if k == 0: sel = "%s #%s-%d.%s" % (c, R.choice(["container","content","meta","details","text","thumbnail","avatar"]), R.randrange(40), cls)
        elif k == 1: sel = ".%s.%s" % (cls, c)
        elif k == 2: sel = "%s[%s] .%s-%d" % (c, R.choice(["is-dark-theme","hidden","has-badge","compact","modern-typography","rounded"]), R.choice(["item","label","icon","title"]), R.randrange(60))
        elif k == 3: sel = "%s:not([%s]) #%s.%s" % (c, R.choice(["hidden","disabled","collapsed"]), R.choice(["button","menu","text"]), c)
        elif k == 4: sel = ".%s-%d:hover .%s-%d" % (R.choice(["yt-spec-button","ripple","chip"]), R.randrange(50), R.choice(["icon","text"]), R.randrange(50))
        elif k == 5: sel = "%s > %s.%s" % (c, R.choice(comps), cls)
        elif k == 6: sel = "html[dark] %s .%s-%d" % (c, R.choice(["title","byline","badge"]), R.randrange(80))
        elif k == 7: sel = ".%s-%d::before" % (R.choice(["badge","ripple","overlay"]), R.randrange(40))
        else: sel = "%s #%s.%s %s.%s" % (c, R.choice(["container","contents","items"]), cls, R.choice(comps), cls)
        decls = ";".join(R.sample(props, R.randrange(2, 7)))
        out.append("%s{%s}" % (sel, decls))
        if i % 500 == 499:
            out.append("@media (max-width:%dpx){.%s-%d{display:none}}" % (R.randrange(500, 1500), R.choice(["item","meta"]), R.randrange(50)))
    return "\n".join(out)

def comment(i):
    return ('<ytd-comment-thread-renderer class="style-scope ytd-item-section-renderer"><ytd-comment-view-model class="style-scope ytd-comment-thread-renderer">'
            '<div id="author-thumbnail" class="style-scope ytd-comment-view-model"><yt-img-shadow class="style-scope ytd-comment-view-model no-transition" width="40"><img class="style-scope yt-img-shadow" width="40" alt=""></yt-img-shadow></div>'
            '<div id="main" class="style-scope ytd-comment-view-model"><div id="header" class="style-scope ytd-comment-view-model"><div id="header-author" class="style-scope ytd-comment-view-model"><h3 class="style-scope ytd-comment-view-model"><a id="author-text" class="yt-simple-endpoint style-scope ytd-comment-view-model" href="/@user%d"><span class="style-scope ytd-comment-view-model">@user%d</span></a></h3>'
            '<span id="published-time-text" class="style-scope ytd-comment-view-model"><a class="yt-simple-endpoint style-scope ytd-comment-view-model" href="/watch?v=x&lc=%d">%d days ago</a></span></div></div>'
            '<div id="comment-content" class="style-scope ytd-comment-view-model"><ytd-text-inline-expander id="expander" class="style-scope ytd-comment-view-model"><div id="content" class="style-scope ytd-text-inline-expander"><yt-attributed-string class="style-scope ytd-text-inline-expander"><span class="yt-core-attributed-string yt-core-attributed-string--white-space-pre-wrap" role="text">%s</span></yt-attributed-string></div></ytd-text-inline-expander></div>'
            '<ytd-comment-engagement-bar class="style-scope ytd-comment-view-model"><div id="toolbar" class="style-scope ytd-comment-engagement-bar"><ytd-toggle-button-renderer class="style-scope ytd-comment-engagement-bar"><yt-button-shape><button class="yt-spec-button-shape-next yt-spec-button-shape-next--text yt-spec-button-shape-next--size-s" aria-label="Like"><div class="yt-spec-button-shape-next__icon"><yt-icon><span class="yt-icon-shape style-scope yt-icon"><div style="width:100%%;height:100%%;fill:currentcolor"><svg viewBox="0 0 24 24" width="24" height="24"><path d="M18.77 11h-4.23l1.52-4.94C16.38 5.03 15.54 4 14.38 4"></path></svg></div></span></yt-icon></div></button></yt-button-shape></ytd-toggle-button-renderer>'
            '<span id="vote-count-middle" class="style-scope ytd-comment-engagement-bar">%d</span><ytd-button-renderer class="style-scope ytd-comment-engagement-bar"><yt-button-shape><button class="yt-spec-button-shape-next yt-spec-button-shape-next--text"><div class="yt-spec-button-shape-next__button-text-content"><span class="yt-core-attributed-string" role="text">Reply</span></div><yt-touch-feedback-shape style="border-radius:inherit"><div class="yt-spec-touch-feedback-shape__stroke"></div><div class="yt-spec-touch-feedback-shape__fill"></div></yt-touch-feedback-shape></button></yt-button-shape></ytd-button-renderer></div></ytd-comment-engagement-bar></div>'
            '</ytd-comment-view-model><div id="replies" class="style-scope ytd-comment-thread-renderer"></div></ytd-comment-thread-renderer>') % (i, i, i, i % 30 + 1, words(R.randrange(5, 60)), R.randrange(1000))

def related(i):
    return ('<ytd-compact-video-renderer class="style-scope ytd-item-section-renderer" lockup="true"><div id="dismissible" class="style-scope ytd-compact-video-renderer">'
            '<ytd-thumbnail use-hovered-property class="style-scope ytd-compact-video-renderer" size="medium" loaded><a id="thumbnail" class="yt-simple-endpoint inline-block style-scope ytd-thumbnail" href="/watch?v=r%d"><yt-image class="style-scope ytd-thumbnail"><img class="yt-core-image yt-core-image--fill-parent-height yt-core-image--fill-parent-width yt-core-image--content-mode-scale-aspect-fill yt-core-image--loaded" alt="" width="168"></yt-image>'
            '<div id="overlays" class="style-scope ytd-thumbnail"><ytd-thumbnail-overlay-time-status-renderer class="style-scope ytd-thumbnail" overlay-style="DEFAULT"><div class="thumbnail-overlay-badge-shape style-scope ytd-thumbnail-overlay-time-status-renderer"><div class="badge-shape-wiz badge-shape-wiz--thumbnail-default badge-shape-wiz--thumbnail-badge" role="img"><div class="badge-shape-wiz__text">%d:%02d</div></div></div></ytd-thumbnail-overlay-time-status-renderer><ytd-thumbnail-overlay-now-playing-renderer class="style-scope ytd-thumbnail"><span class="style-scope ytd-thumbnail-overlay-now-playing-renderer">Now playing</span></ytd-thumbnail-overlay-now-playing-renderer></div></a></ytd-thumbnail>'
            '<div class="details style-scope ytd-compact-video-renderer"><div class="metadata style-scope ytd-compact-video-renderer"><a class="yt-simple-endpoint style-scope ytd-compact-video-renderer" href="/watch?v=r%d"><h3 class="style-scope ytd-compact-video-renderer"><span id="video-title" class="style-scope ytd-compact-video-renderer" title="t">%s</span></h3>'
            '<div class="secondary-metadata style-scope ytd-compact-video-renderer"><ytd-video-meta-block class="compact style-scope ytd-compact-video-renderer"><div id="metadata" class="style-scope ytd-video-meta-block"><div id="byline-container" class="style-scope ytd-video-meta-block"><ytd-channel-name id="channel-name" class="style-scope ytd-video-meta-block"><div id="container" class="style-scope ytd-channel-name"><div id="text-container" class="style-scope ytd-channel-name"><yt-formatted-string id="text" class="style-scope ytd-channel-name">Channel %d</yt-formatted-string></div></div><ytd-badge-supported-renderer class="style-scope ytd-channel-name"></ytd-badge-supported-renderer></ytd-channel-name></div>'
            '<div id="metadata-line" class="style-scope ytd-video-meta-block"><span class="inline-metadata-item style-scope ytd-video-meta-block">%dK views</span><span class="inline-metadata-item style-scope ytd-video-meta-block">%d months ago</span></div></div></ytd-video-meta-block></div></a></div>'
            '<div id="menu" class="style-scope ytd-compact-video-renderer"><ytd-menu-renderer class="style-scope ytd-compact-video-renderer"><yt-icon-button id="button" class="dropdown-trigger style-scope ytd-menu-renderer"><button id="button" class="style-scope yt-icon-button" aria-label="Action menu"><yt-icon class="style-scope ytd-menu-renderer"></yt-icon></button></yt-icon-button></ytd-menu-renderer></div></div></div></ytd-compact-video-renderer>') % (i, R.randrange(60), R.randrange(60), i, words(R.randrange(4, 14)), i, R.randrange(999), R.randrange(12))

def guide(i):
    return '<ytd-guide-entry-renderer class="style-scope ytd-guide-section-renderer"><a id="endpoint" class="yt-simple-endpoint style-scope ytd-guide-entry-renderer" href="/c%d"><tp-yt-paper-item class="style-scope ytd-guide-entry-renderer" role="link"><yt-icon class="guide-icon style-scope ytd-guide-entry-renderer"></yt-icon><yt-formatted-string class="title style-scope ytd-guide-entry-renderer">%s</yt-formatted-string></tp-yt-paper-item></a></ytd-guide-entry-renderer>' % (i, words(2))

def yt_page(ncomments, nrelated, nrules):
    css = gen_css(nrules)
    body = ['<ytd-app><div id="content" class="style-scope ytd-app"><ytd-masthead id="masthead" class="style-scope ytd-app"><div id="container" class="style-scope ytd-masthead"><ytd-searchbox class="style-scope ytd-masthead"><form><input id="search" name="search_query" placeholder="Search"></form></ytd-searchbox><div id="buttons" class="style-scope ytd-masthead">' + "".join('<ytd-topbar-menu-button-renderer class="style-scope ytd-masthead"><yt-icon></yt-icon></ytd-topbar-menu-button-renderer>' for _ in range(4)) + '</div></div></ytd-masthead>',
            '<tp-yt-app-drawer id="guide"><ytd-guide-renderer class="style-scope ytd-app">' + "".join(guide(i) for i in range(60)) + '</ytd-guide-renderer></tp-yt-app-drawer>',
            '<ytd-watch-flexy class="style-scope ytd-page-manager" flexy><div id="columns" class="style-scope ytd-watch-flexy" style="display:flex"><div id="primary" class="style-scope ytd-watch-flexy" style="flex:1;min-width:0"><ytd-player id="ytd-player"><div id="movie_player" class="html5-video-player ytp-hide-controls" style="position:relative;aspect-ratio:16/9;background:#000"><div class="html5-video-container"><video class="video-stream html5-main-video" style="width:100%;height:100%"></video></div>' + "".join('<div class="ytp-chrome-bottom-%d"><button class="ytp-button">b</button><span class="ytp-time-current">1:2%d</span></div>' % (j, j % 10) for j in range(40)) + '</div></ytd-player>',
            '<ytd-watch-metadata class="watch-active-metadata style-scope ytd-watch-flexy"><div id="title" class="style-scope ytd-watch-metadata"><h1 class="style-scope ytd-watch-metadata"><yt-formatted-string class="style-scope ytd-watch-metadata">%s</yt-formatted-string></h1></div><div id="description" class="style-scope ytd-watch-metadata"><ytd-text-inline-expander>%s</ytd-text-inline-expander></div></ytd-watch-metadata>' % (words(10), words(300)),
            '<ytd-comments id="comments"><ytd-item-section-renderer id="sections" class="style-scope ytd-comments"><div id="contents" class="style-scope ytd-item-section-renderer">' + "".join(comment(i) for i in range(ncomments)) + '</div></ytd-item-section-renderer></ytd-comments></div>',
            '<div id="secondary" class="style-scope ytd-watch-flexy" style="width:402px;flex:none"><ytd-watch-next-secondary-results-renderer><yt-chip-cloud-renderer>' + "".join('<yt-chip-cloud-chip-renderer class="style-scope yt-chip-cloud-renderer"><yt-formatted-string>%s</yt-formatted-string></yt-chip-cloud-chip-renderer>' % words(1) for _ in range(12)) + '</yt-chip-cloud-renderer><div id="items" class="style-scope ytd-watch-next-secondary-results-renderer">' + "".join(related(i) for i in range(nrelated)) + '</div></ytd-watch-next-secondary-results-renderer></div></div></ytd-watch-flexy></div></ytd-app>']
    html = "".join(body)
    js = TIMER + r"""
const CSS = %s;
const HTML = %s;
test(() => {
  bench('yt: style sheet parse (%d rules)', () => { const s = document.createElement('style'); s.textContent = CSS; document.head.appendChild(s); });
  bench('yt: innerHTML parse of the page', () => { const d = document.createElement('div'); d.id = 'app-root'; d.innerHTML = HTML; document.body.appendChild(d); });
  bench('yt: first style and layout', () => { document.body.offsetHeight; });
  console.log('INFO elements ' + document.getElementsByTagName('*').length);
  bench('yt: getComputedStyle of 300 elements', () => { const all = document.querySelectorAll('span, a, div'); let n = 0; for (let i = 0; i < all.length && i < 3000; i += 10) n += getComputedStyle(all[i]).color.length; return n; });
  bench('yt: dark theme toggle on html (restyle all), then layout', (r) => { document.documentElement.toggleAttribute('dark'); document.body.offsetHeight; }, 4);
  bench('yt: 20 comments appended, then layout', () => { const c = document.getElementById('contents'); const t = document.createElement('template'); let s = ''; for (let i = 0; i < 20; i++) s += c.children[i].outerHTML; t.innerHTML = s; c.appendChild(t.content); document.body.offsetHeight; }, 5);
  bench('yt: hover class on 50 thumbnails, each then layout', () => { const t = document.querySelectorAll('ytd-thumbnail'); for (let i = 0; i < 50 && i < t.length; i++) { t[i].classList.toggle('ripple-7'); document.body.offsetHeight; } }, 3);
  bench('yt: text of 30 titles changed, each then layout', () => { const t = document.querySelectorAll('#video-title'); for (let i = 0; i < 30 && i < t.length; i++) { t[i].textContent += '.'; document.body.offsetHeight; } }, 3);
  bench('yt: viewport-ish resize of primary column, then layout', (r) => { document.getElementById('primary').style.maxWidth = (r %% 2 ? 900 : 1100) + 'px'; document.body.offsetHeight; }, 4);
  bench('yt: querySelectorAll x200', () => { let n = 0; for (let i = 0; i < 200; i++) n += document.querySelectorAll('ytd-comment-view-model #author-text span').length; return n; });
  bench('yt: page removed (teardown of the DOM)', () => { document.getElementById('app-root').remove(); document.body.offsetHeight; });
}, 'bench');
""" % (repr(css), repr(html), nrules)
    return "<!doctype html><meta charset=utf-8><title>yt bench</title>" + HARNESS + "<body><script>" + js + "</script></body>"

# ---------- A big static document: the parser, style and layout of markup as it is loaded ----------
def static_page(nsections):
    css = """body{font:16px/1.5 serif;margin:0 auto;max-width:900px;padding:0 20px}h2{font-size:1.5em;border-bottom:1px solid #ccc}
p{margin:.5em 0}a{color:#36c}table{border-collapse:collapse;width:100%}td,th{border:1px solid #aaa;padding:2px 4px}
ul.toc li{list-style:none}.note{background:#eef;padding:8px;border-left:4px solid #88f}code{font-family:monospace;background:#f6f6f6}
.infobox{float:right;width:250px;margin:0 0 1em 1em;font-size:88%}.infobox th{text-align:left}"""
    parts = ["<!doctype html><meta charset=utf-8><title>static doc</title>", HARNESS, "<script>const T0 = performance.now();</script><style>", css, "</style><body><h1>A long article</h1><ul class=toc>"]
    parts += ["<li><a href='#s%d'>Section %d</a></li>" % (i, i) for i in range(nsections)]
    parts.append("</ul>")
    for i in range(nsections):
        parts.append("<h2 id='s%d'>Section %d %s</h2>" % (i, i, words(3)))
        if i % 3 == 0:
            parts.append("<table class=infobox><tr><th colspan=2>%s</th></tr>%s</table>" % (words(2), "".join("<tr><th>%s</th><td>%s</td></tr>" % (words(1), words(3)) for _ in range(8))))
        for p in range(6):
            parts.append("<p>%s <a href='/wiki/%s'>%s</a> %s <b>%s</b> <i>%s</i> <code>%s</code> %s.</p>" % (words(25), words(1), words(2), words(20), words(2), words(3), words(1), words(15)))
        if i % 4 == 1:
            parts.append("<div class=note>%s</div>" % words(30))
        if i % 5 == 2:
            parts.append("<table><tr>%s</tr>%s</table>" % ("".join("<th>%s</th>" % words(1) for _ in range(5)), "".join("<tr>%s</tr>" % "".join("<td>%s</td>" % words(2) for _ in range(5)) for _ in range(10))))
        if i % 6 == 3:
            parts.append("<ul>%s</ul>" % "".join("<li>%s <a href='#'>%s</a></li>" % (words(8), words(2)) for _ in range(10)))
    parts.append(TIMER.join(["<script>", ""]) + """
test(() => { const t1 = now(); document.body.offsetHeight; const t2 = now(); console.log('BENCH static: parse until script ' + (t1 - T0).toFixed(2)); console.log('BENCH static: first style and layout ' + (t2 - t1).toFixed(2));
 console.log('INFO elements ' + document.getElementsByTagName('*').length);
 bench('static: getBoundingClientRect of every 10th p', () => { const ps = document.querySelectorAll('p'); let n = 0; for (let i = 0; i < ps.length; i += 10) n += ps[i].getBoundingClientRect().top; return n; });
 bench('static: font-size change on body (relayout all)', (r) => { document.body.style.fontSize = (r % 2 ? 15 : 17) + 'px'; document.body.offsetHeight; }, 4);
}, 'bench');</script>""")
    return "".join(parts)

open(os.path.join(OUT, "yt-heavy.html"), "w").write(yt_page(400, 60, 6000))
open(os.path.join(OUT, "yt-light.html"), "w").write(yt_page(100, 20, 1500))
open(os.path.join(OUT, "static-doc.html"), "w").write(static_page(400))
for f in sorted(os.listdir(OUT)): print(f, os.path.getsize(os.path.join(OUT, f)))
