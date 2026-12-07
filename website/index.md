---
layout: default
title: "OpenSky: The Open Flight Simulator"
description: "Free, open-source VFR flight simulator for Windows and Linux with 120 Hz JSBSim physics, terrain-coupled weather, and real-time terrain streaming."
image: /assets/images/ultra-picos-de-europa.webp
permalink: /
---
{% assign latest = site.data.github_releases.latest_core %}

<section class="hero" aria-labelledby="page-title">
  <div class="hero-stage">
    <img class="hero-bg" src="{{ '/assets/images/ultra-picos-de-europa.webp' | relative_url }}" alt="OpenSky flight through the Picos de Europa in F3 Ultra" width="3840" height="2160" fetchpriority="high">
    <span class="hero-coord">43°13'N 004°50'W · F3 ULTRA 4K</span>
    <div class="hero-scrim">
      <div class="hero-meta">
        <span class="tag" data-gh-latest-version>v{{ latest.version | default: "0.3.7" }}</span>
        <span class="mono">Windows x64 · Linux · Open Source</span>
      </div>
      <h1 id="page-title">Fly Iberia in real-time weather and 4K terrain.</h1>
      <p class="hero-lead">Free-roam VFR flight simulation powered by 120 Hz JSBSim dynamics, an 8-level terrain-coupled atmosphere, and live IGN PNOA scenery streaming.</p>
      <div class="actions">
        <a class="btn btn-primary" href="{{ latest.url | default: site.release_url }}" data-gh-latest-link>Download <span data-gh-latest-version>v{{ latest.version | default: "0.3.7" }}</span></a>
        <a class="btn" href="#reels">Watch 60 FPS Reels</a>
        <a class="btn" href="{{ '/releases/' | relative_url }}">Releases &amp; Vlog</a>
      </div>
    </div>
  </div>
</section>

<section class="sec" id="features" aria-labelledby="features-title">
  <div class="sec-head">
    <div>
      <span class="mono">Architecture</span>
      <h2 id="features-title">Built for honest VFR flying</h2>
    </div>
  </div>
  <div class="spec-strip">
    <div class="spec-item">
      <div class="spec-num">01</div>
      <h3>120 Hz JSBSim &amp; Systems</h3>
      <p>Fly the factory Cessna 172S or standalone aircraft add-ons with full electrical, fuel, ignition, and persistent parking state.</p>
    </div>
    <div class="spec-item">
      <div class="spec-num">02</div>
      <h3>Self-Contained Weather</h3>
      <p>An 8-level terrain-adaptive Iberian solver drives clouds, wind shear, turbulence, and rain directly from the simulation clock.</p>
    </div>
    <div class="spec-item">
      <div class="spec-num">03</div>
      <h3>CDLOD Streaming &amp; Packs</h3>
      <p>Async terrain tiles prioritize forward flight with IGN PNOA orthophotos, regional architecture, and habitat vegetation.</p>
    </div>
  </div>
</section>

<section class="sec" id="reels" aria-labelledby="reels-title">
  <div class="sec-head">
    <div>
      <span class="mono">Vertical · 1080×1920 · 60 FPS</span>
      <h2 id="reels-title">Social Reels &amp; Flight Captures</h2>
      <p>Native F3 Ultra vertical captures from the 0.3.7 core release, the P2002 Sierra add-on, and the Northern Spain terrain channels, synced from GitHub Releases.</p>
    </div>
    <a class="btn" href="{{ '/releases/' | relative_url }}">All releases &amp; videos →</a>
  </div>
  <div class="reels">
    <figure class="reel">
      <video controls playsinline preload="none" width="1080" height="1920" poster="{{ '/assets/images/opensky-037-zaragoza-f3.png' | relative_url }}">
        <source src="https://github.com/BeamAudio/OpenSky/releases/download/v0.3.7/OpenSky-0.3.7-promo.mp4" type="video/mp4">
      </video>
      <figcaption>
        <span class="tag">9:16 · 60 FPS · CORE 0.3.7</span>
        <h3>OpenSky 0.3.7 Release</h3>
        <p>Volumetric rock PBR, pre-baked FFT water, and the 60 FPS Renoir F1 gate.</p>
      </figcaption>
    </figure>
    <figure class="reel">
      <video controls playsinline preload="none" width="1080" height="1920" poster="{{ '/assets/images/opensky-p2002-sierra-cockpit.png' | relative_url }}">
        <source src="https://github.com/BeamAudio/OpenSky/releases/download/aircraft-p2002-sierra-0.2.0-beta/OpenSky-Aircraft-p2002_sierra-0.2.0-beta-promo.mp4" type="video/mp4">
      </video>
      <figcaption>
        <span class="tag">9:16 · 60 FPS · AIRCRAFT 0.2.0-beta</span>
        <h3>P2002 Sierra 0.2.0-beta</h3>
        <p>Rotax 912 ULS, glass AvionicsStack, and the cobalt/copper livery.</p>
      </figcaption>
    </figure>
    <figure class="reel">
      <video controls playsinline preload="none" width="1080" height="1920" poster="{{ '/assets/images/ultra-picos-de-europa.webp' | relative_url }}">
        <source src="https://github.com/BeamAudio/OpenSky/releases/download/terrain-northern-spain-1.0/OpenSky-Terrain-1.0-northern-spain-promo.mp4" type="video/mp4">
      </video>
      <figcaption>
        <span class="tag">9:16 · 60 FPS · SCENERY 1.0</span>
        <h3>Northern Spain Terrain Pack 1.0</h3>
        <p>Santander, San Sebastián, Picos de Europa, Rías Baixas, and Segovia.</p>
      </figcaption>
    </figure>
    {% for v in site.data.github_releases.videos %}
      {% if v.name contains 'weather_release' or v.name contains 'regional_scenery' or (v.name contains 'OpenSky-' and v.name contains '-promo.mp4') %}
      {% unless v.name contains 'OpenSky-0.3.7-promo' or v.name contains 'OpenSky-Aircraft-p2002_sierra-0.2.0-beta-promo' or v.name contains 'OpenSky-Terrain-1.0-northern-spain-promo' %}
      <figure class="reel">
        <video controls playsinline preload="none" width="1080" height="1920">
          <source src="{{ v.url }}" type="video/mp4">
        </video>
        <figcaption>
          <span class="tag">9:16 · 60 FPS</span>
          <h3>{{ v.name | remove: '.mp4' | replace: '-', ' ' | replace: '_', ' ' }}</h3>
          <p>{{ v.title }} · {{ v.published_at }}</p>
        </figcaption>
      </figure>
      {% endunless %}
      {% endif %}
    {% endfor %}
  </div>
</section>

<section class="sec" id="gallery" aria-labelledby="gallery-title">
  <div class="sec-head">
    <div>
      <span class="mono">F3 Ultra · 3840×2160</span>
      <h2 id="gallery-title">Northern Iberia in 4K</h2>
    </div>
  </div>
  <div class="grid-2">
    {% for scene in site.data.scenes %}
    <figure class="shot">
      <a href="{{ scene.image | relative_url }}"><img src="{{ scene.image | relative_url }}" alt="{{ scene.name | escape }}" width="3840" height="2160" loading="lazy"></a>
      <figcaption>
        <span><strong>{{ scene.name }}</strong> — {{ scene.description }}</span>
        <span class="mono">4K</span>
      </figcaption>
    </figure>
    {% endfor %}
  </div>
</section>

<section class="sec" id="sierra" aria-labelledby="sierra-title">
  <div class="sec-head">
    <div>
      <span class="mono">Standalone Aircraft Channel · 0.2.0-beta</span>
      <h2 id="sierra-title">OpenSky P2002 Sierra</h2>
      <p>Released at <code>0.2.0-beta</code> with a calibrated Rotax 912 ULS flight model, an animated AvionicsStack glass GPS/AP module, a 3D dual-yoke cockpit, and F3 canopy rain refraction. Installs independently of the core simulator.</p>
    </div>
  </div>
  <div class="grid-3">
    {% for view in site.data.sierra %}
    <figure class="shot">
      <a href="{{ view.image | relative_url }}"><img src="{{ view.image | relative_url }}" alt="P2002 Sierra {{ view.name | escape }}" width="{{ view.width }}" height="{{ view.height }}" loading="lazy"></a>
      <figcaption><strong>{{ view.name }}</strong><span class="mono">P2002</span></figcaption>
    </figure>
    {% endfor %}
  </div>
</section>

<section class="sec" aria-labelledby="updates-title">
  <div class="sec-head">
    <div>
      <span class="mono">Synced with GitHub</span>
      <h2 id="updates-title">Releases, Vlog &amp; Activity</h2>
    </div>
    <a class="btn" href="{{ '/releases/' | relative_url }}">All releases &amp; vlog →</a>
  </div>
  {% assign stats = site.data.github_activity.repo_stats %}
  <div class="activity-bar">
    <span class="activity-stat"><span class="mono">Latest</span><strong data-gh-latest-version>v{{ latest.version | default: "0.3.7" }}</strong></span>
    <span class="activity-stat"><span class="mono">Releases</span><strong>{{ site.data.github_releases.releases.size }}</strong></span>
    <span class="activity-stat"><span class="mono">Contributors</span><strong>{{ site.data.github_activity.contributors.size }}</strong></span>
    <span class="activity-stat"><span class="mono">Stars</span><strong>{{ stats.stars | default: 0 }}</strong></span>
    <span class="activity-stat"><span class="mono">Last Push</span><strong>{{ stats.pushed_at | default: "" }}</strong></span>
  </div>
  <div class="feed">
    {% for rel in site.data.github_releases.releases limit:3 %}
    <article class="feed-row">
      <span class="mono">{{ rel.published_at }} · {{ rel.channel }}</span>
      <div>
        <h3><a href="{{ rel.url }}">{{ rel.name }}</a></h3>
        {% if rel.summary != "" %}<p>{{ rel.summary }}</p>{% endif %}
      </div>
      <a class="btn" href="{{ rel.url }}">Release →</a>
    </article>
    {% endfor %}
    {% for post in site.posts limit:2 %}
    <article class="feed-row">
      <span class="mono">{{ post.date | date: "%Y-%m-%d" }} · vlog</span>
      <div>
        <h3><a href="{{ post.url | relative_url }}">{{ post.title }}</a></h3>
        <p>{{ post.description }}</p>
      </div>
      <a class="btn" href="{{ post.url | relative_url }}">Read →</a>
    </article>
    {% endfor %}
  </div>
  <div class="activity-grid">
    <div class="activity-box">
      <h3>Recent Commits (<span class="mono">main</span>)</h3>
      <div class="commit-list" data-gh-commits>
        {% for c in site.data.github_activity.commits limit:5 %}
        <div class="commit-row">
          <span class="mono">{{ c.sha }}</span>
          <div>
            <a href="{{ c.url }}">{{ c.message }}</a>
            <div class="muted" style="font-size:.78rem">{{ c.date }}{% if c.author != "" %} · {{ c.author }}{% endif %}</div>
          </div>
        </div>
        {% endfor %}
      </div>
    </div>
    <div class="activity-box">
      <h3>Contributors</h3>
      <div class="contrib-list" data-gh-contributors>
        {% for u in site.data.github_activity.contributors %}
        <a class="contrib-chip" href="{{ u.url }}">
          <img src="{{ u.avatar_url }}" alt="" width="24" height="24" loading="lazy">
          <span>{{ u.login }}</span>
          <span class="mono">{{ u.contributions }}</span>
        </a>
        {% endfor %}
      </div>
      <p class="muted" style="margin:.9rem 0 0;font-size:.84rem">
        Open source under MIT + LGPL. <a href="{{ site.github_url }}/blob/main/CONTRIBUTING.md">Contribute →</a>
      </p>
    </div>
  </div>
</section>
