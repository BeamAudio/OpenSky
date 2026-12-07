(() => {
  const CACHE_KEY = "opensky_gh_activity_v2";
  const BASE = "https://api.github.com/repos/BeamAudio/OpenSky";

  function classify(r) {
    const text = `${r.tag_name} ${r.name} ${(r.assets || []).map(a => a.name).join(" ")}`.toLowerCase();
    if (text.includes("aircraft") || text.includes("p2002") || text.includes("sierra")) return "aircraft";
    if (r.tag_name.toLowerCase().startsWith("terrain") || (text.includes("terrain-") && !text.includes("opensky-0."))) return "terrain";
    return "core";
  }

  function el(tag, cls, text) {
    const node = document.createElement(tag);
    if (cls) node.className = cls;
    if (text !== undefined) node.textContent = text;
    return node;
  }

  function applyReleases(releases) {
    const core = releases.find(r => classify(r) === "core" && !r.prerelease) || releases[0];
    if (!core) return;
    const ver = (core.tag_name || "").replace(/^v/, "");
    document.querySelectorAll("[data-gh-latest-version]").forEach(n => { n.textContent = `v${ver}`; });
    document.querySelectorAll("[data-gh-latest-link]").forEach(n => { n.href = core.html_url; });
  }

  function applyCommits(commits) {
    document.querySelectorAll("[data-gh-commits]").forEach(box => {
      const isFeed = box.classList.contains("feed");
      const list = commits.slice(0, isFeed ? 6 : 5);
      box.replaceChildren(...list.map(c => {
        const sha = (c.sha || "").slice(0, 7);
        const date = ((c.commit && c.commit.author && c.commit.author.date) || "").slice(0, 10);
        const author = (c.author && c.author.login) || (c.commit && c.commit.author && c.commit.author.name) || "";
        const msg = ((c.commit && c.commit.message) || "").split("\n")[0];
        if (isFeed) {
          const art = el("article", "feed-row");
          art.append(el("span", "mono", `${date} · ${sha}`));
          const body = el("div");
          const h3 = el("h3");
          const link = el("a", "", msg);
          link.href = c.html_url;
          h3.append(link);
          body.append(h3);
          if (author) body.append(el("p", "", author));
          const btn = el("a", "btn", "Commit →");
          btn.href = c.html_url;
          art.append(body, btn);
          return art;
        }
        const row = el("div", "commit-row");
        row.append(el("span", "mono", sha));
        const body = el("div");
        const link = el("a", "", msg);
        link.href = c.html_url;
        const meta = el("div", "muted", author ? `${date} · ${author}` : date);
        meta.style.fontSize = ".78rem";
        body.append(link, meta);
        row.append(body);
        return row;
      }));
    });
  }

  function applyContributors(contributors) {
    document.querySelectorAll("[data-gh-contributors]").forEach(box => {
      box.replaceChildren(...contributors.filter(u => u.login).map(u => {
        const chip = el("a", "contrib-chip");
        chip.href = u.html_url;
        const img = el("img");
        img.src = u.avatar_url;
        img.alt = "";
        img.width = 24;
        img.height = 24;
        img.loading = "lazy";
        chip.append(img, el("span", "", u.login), el("span", "mono", String(u.contributions || 0)));
        return chip;
      }));
    });
  }

  function initFilters() {
    const buttons = document.querySelectorAll("[data-channel-filter]");
    const items = document.querySelectorAll("[data-channel-item]");
    if (!buttons.length || !items.length) return;
    buttons.forEach(btn => {
      btn.addEventListener("click", () => {
        const target = btn.getAttribute("data-channel-filter");
        buttons.forEach(b => b.classList.toggle("is-active", b === btn));
        items.forEach(item => {
          const ch = item.getAttribute("data-channel-item");
          item.style.display = target === "all" || ch === target ? "" : "none";
        });
      });
    });
  }

  async function refreshFromGitHub() {
    try {
      const cached = sessionStorage.getItem(CACHE_KEY);
      if (cached) {
        const p = JSON.parse(cached);
        if (Date.now() - p.ts < 600000) {
          if (Array.isArray(p.releases)) applyReleases(p.releases);
          if (Array.isArray(p.commits)) applyCommits(p.commits);
          if (Array.isArray(p.contributors)) applyContributors(p.contributors);
          return;
        }
      }
      const headers = { Accept: "application/vnd.github+json" };
      const needCommits = document.querySelector("[data-gh-commits]") !== null;
      const needContribs = document.querySelector("[data-gh-contributors]") !== null;
      const [relRes, comRes, conRes] = await Promise.all([
        fetch(`${BASE}/releases?per_page=15`, { headers }),
        needCommits ? fetch(`${BASE}/commits?sha=main&per_page=6`, { headers }) : Promise.resolve(null),
        needContribs ? fetch(`${BASE}/contributors?per_page=12`, { headers }) : Promise.resolve(null),
      ]);
      const payload = { ts: Date.now(), releases: null, commits: null, contributors: null };
      if (relRes && relRes.ok) {
        payload.releases = await relRes.json();
        if (Array.isArray(payload.releases) && payload.releases.length) applyReleases(payload.releases);
      }
      if (comRes && comRes.ok) {
        payload.commits = await comRes.json();
        if (Array.isArray(payload.commits) && payload.commits.length) applyCommits(payload.commits);
      }
      if (conRes && conRes.ok) {
        payload.contributors = await conRes.json();
        if (Array.isArray(payload.contributors) && payload.contributors.length) applyContributors(payload.contributors);
      }
      sessionStorage.setItem(CACHE_KEY, JSON.stringify(payload));
    } catch (_) {
      // Static Jekyll build data remains active offline or when rate-limited.
    }
  }

  initFilters();
  refreshFromGitHub();
})();
