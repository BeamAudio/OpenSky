---
layout: default
title: "OpenSky: The Open Flight Simulator"
description: "OpenSky is a free, open flight simulator for Windows and Linux. It is built for VFR and supports instrument flying, with physics-based weather and real-time terrain streaming."
image: /assets/images/ultra-picos-de-europa.webp
permalink: /
---
<section class="hero" aria-labelledby="page-title">
  <div class="hero-copy">
    <p class="eyebrow">Free and open source · Windows and Linux</p>
    <h1 id="page-title"><span>OpenSky:</span> The Open Flight Simulator</h1>
    <p class="hero-lead">Fly by landmarks, navigate by instruments, or combine both. OpenSky is a free-roam flight simulator built for visual flight rules (VFR), with a working instrument panel and simulated avionics.</p>
    <div class="actions">
      <a class="button button-primary" href="{{ site.release_url }}">Get the simulator</a>
      <a class="button" href="#videos">Watch gameplay</a>
    </div>
  </div>
  <figure class="hero-art">
    <a href="{{ page.image | relative_url }}"><img src="{{ page.image | relative_url }}" alt="OpenSky flight through the Picos de Europa in F3 Ultra" width="3840" height="2160" fetchpriority="high"></a>
    <figcaption class="hero-caption">Picos de Europa · Native 4K · F3 Ultra</figcaption>
  </figure>
</section>

<section class="section" id="features" aria-labelledby="features-title">
  <div class="section-heading">
    <h2 id="features-title">Flight, weather and scenery</h2>
  </div>
  <div class="feature-grid">
    <article class="feature-card">
      <h3>Hands-on flying</h3>
      <p>Start the 172S, manage fuel and electrical systems, and use the panel to tune navigation radios. JSBSim computes flight dynamics at 120 Hz. After landing and parking, the aircraft, fuel and condition carry over to the next flight.</p>
    </article>
    <article class="feature-card">
      <h3>Weather that responds to terrain</h3>
      <p>Wind, moisture and terrain shape clouds, turbulence and precipitation in the same simulated atmosphere the aircraft flies through. The weather evolves with the simulation clock and runs without a live weather feed.</p>
    </article>
    <article class="feature-card">
      <h3>Terrain that streams as you fly</h3>
      <p>Scenery loads around the aircraft, prioritizing detail nearby. Regional packs include local architecture, vegetation and terrain. Where available, IGN PNOA aerial imagery adds photographic detail.</p>
    </article>
  </div>
</section>

<section class="section" id="videos" aria-labelledby="videos-title">
  <div class="section-heading">
    <h2 id="videos-title">F3 Ultra flight videos</h2>
    <p>Watch the published simulator trailer and the Catalan scenery showcase. The new flights featuring the OpenSky P2002 Sierra are in development.</p>
  </div>
  <div class="media-grid">
    <figure class="media-card">
      <video controls playsinline preload="none" width="1080" height="1920" poster="{{ '/assets/images/opensky-036-trailer.png' | relative_url }}" aria-label="OpenSky 0.3.6 release trailer">
        <source src="https://github.com/BeamAudio/OpenSky/releases/download/v0.3.6/opensky-promo-release-0.3.6.mp4" type="video/mp4">
      </video>
      <figcaption><h3>OpenSky 0.3.6 release trailer</h3><p>Ultra lighting, aircraft reflections and scenery streaming. <a href="https://github.com/BeamAudio/OpenSky/releases/download/v0.3.6/opensky-promo-release-0.3.6.mp4">Open video</a></p></figcaption>
    </figure>
    <figure class="media-card">
      <video controls playsinline preload="none" width="1080" height="1920" poster="{{ '/assets/images/opensky-catalan-trailer.png' | relative_url }}" aria-label="Catalan scenery showcase">
        <source src="https://raw.githubusercontent.com/BeamAudio/OpenSky/v0.3.6/docs/videos/releases/catalan-terrain-1.0/opensky-promo-catalan-scenery.mp4" type="video/mp4">
      </video>
      <figcaption><h3>Catalan scenery showcase</h3><p>Fishing villages, city streets, wetlands and mountain valleys. <a href="https://raw.githubusercontent.com/BeamAudio/OpenSky/v0.3.6/docs/videos/releases/catalan-terrain-1.0/opensky-promo-catalan-scenery.mp4">Open video</a></p></figcaption>
    </figure>
  </div>
</section>

<section class="section" id="gallery" aria-labelledby="images-title">
  <div class="section-heading">
    <h2 id="images-title">Northern scenery in 4K Ultra</h2>
    <p>Select any image to open the full, uncropped 3840×2160 capture.</p>
  </div>
  <div class="media-grid scenic-grid">
    {% for scene in site.data.scenes %}
    <figure class="media-card">
      <a href="{{ scene.image | relative_url }}"><img src="{{ scene.image | relative_url }}" alt="OpenSky flight over {{ scene.name | escape }} in F3 Ultra" width="3840" height="2160" loading="lazy"></a>
      <figcaption><h3>{{ scene.name }}</h3><p>{{ scene.description }}</p></figcaption>
    </figure>
    {% endfor %}
  </div>
  <p class="feature-footnote">Captured from the development build at F3 Ultra with the maximum terrain radius and IGN PNOA orthophotos. Weather and lighting were staged for the stills.</p>
</section>

<section class="section" id="sierra" aria-labelledby="sierra-title">
  <div class="section-heading">
    <h2 id="sierra-title">OpenSky P2002 Sierra</h2>
    <p>Original exterior, panel and cabin renders of the standalone aircraft in development. Release follows systems and flight model validation.</p>
  </div>
  <div class="media-grid scenic-grid sierra-grid">
    {% for view in site.data.sierra %}
    <figure class="media-card">
      <a href="{{ view.image | relative_url }}"><img src="{{ view.image | relative_url }}" alt="OpenSky P2002 Sierra studio render: {{ view.name | escape }}" width="{{ view.width }}" height="{{ view.height }}" loading="lazy"></a>
      <figcaption>{{ view.name }}</figcaption>
    </figure>
    {% endfor %}
  </div>
</section>

<section class="section" aria-labelledby="distribution-title">
  <div class="split-panel">
    <div><h2 id="distribution-title">Install OpenSky and explore</h2></div>
    <div>
      <p>Get the current Windows build on GitHub or follow the Linux build instructions. The core simulator includes its factory aircraft and Aragón baseline scenery. Optional aircraft and regional packs have their own releases and compatibility notes.</p>
      <div class="actions">
        <a class="button button-primary" href="{{ site.release_url }}">Latest public release</a>
        <a class="button" href="{{ site.github_url }}#linux-build-from-source">Build on Linux</a>
      </div>
    </div>
  </div>
</section>

<section class="section" aria-labelledby="journal-title">
  <div class="latest-card">
    <div><h2 id="journal-title">Release journal</h2><p>Follow simulator updates, aircraft releases and regional scenery packs.</p></div>
    <a class="button" href="{{ '/releases/' | relative_url }}">Read the journal</a>
  </div>
</section>
