---
layout: default
title: "OpenSky: The Open Flight Simulator"
description: "OpenSky is a free, open flight simulator for Windows and Linux. It is built for VFR and supports instrument flying, with physics-based weather and real-time terrain streaming."
image: /assets/images/opensky-037-santander-f3.png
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
    <a href="{{ page.image | relative_url }}"><img src="{{ page.image | relative_url }}" alt="OpenSky P2002 Sierra development model above the Santander coast in F3 Ultra" width="1080" height="1920" fetchpriority="high"></a>
    <figcaption class="hero-caption">Santander, Cantabria · Sierra development preview · F3 Ultra</figcaption>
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

<section class="section" aria-labelledby="images-title">
  <div class="section-heading">
    <h2 id="images-title">Full resolution game captures</h2>
    <p>Open any image to see the complete uncropped frame at 1080×1920.</p>
  </div>
  <div class="media-grid media-grid--three">
    <figure class="media-card"><a href="{{ '/assets/images/opensky-037-zaragoza-f3.png' | relative_url }}"><img src="{{ '/assets/images/opensky-037-zaragoza-f3.png' | relative_url }}" alt="Chase view above the streets of Zaragoza" width="1080" height="1920" loading="lazy"></a><figcaption>Zaragoza · Core simulator preview</figcaption></figure>
    <figure class="media-card"><a href="{{ '/assets/images/opensky-037-weather-f3.png' | relative_url }}"><img src="{{ '/assets/images/opensky-037-weather-f3.png' | relative_url }}" alt="Dynamic weather in the Zaragoza flight" width="1080" height="1920" loading="lazy"></a><figcaption>Zaragoza · Dynamic weather</figcaption></figure>
    <figure class="media-card"><a href="{{ '/assets/images/opensky-037-santander-f3.png' | relative_url }}"><img src="{{ '/assets/images/opensky-037-santander-f3.png' | relative_url }}" alt="Chase view above the waterfront in Santander" width="1080" height="1920" loading="lazy"></a><figcaption>Santander · Northern Spain scenery</figcaption></figure>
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
