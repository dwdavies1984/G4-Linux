/* G4 Linux website: the screenshot gallery's previous and next buttons and
   arrow keys. The page works without it (the gallery still scrolls). */
(function () {
  "use strict";
  document.documentElement.classList.add("js");

  function start() {
    var gallery = document.querySelector("[data-gallery]");
    if (!gallery) return;
    var track = gallery.querySelector(".gallery-track");
    var slides = Array.prototype.slice.call(track.querySelectorAll(".slide"));
    var prev = gallery.querySelector("[data-prev]");
    var next = gallery.querySelector("[data-next]");
    var count = gallery.querySelector("[data-index]");
    var still = window.matchMedia && window.matchMedia("(prefers-reduced-motion: reduce)").matches;
    var current = -1;
    var visible = false;
    if (!slides.length) return;

    // The slide nearest the middle of the track.
    function nearest() {
      var middle = track.scrollLeft + track.clientWidth / 2, best = 0, gap = Infinity;
      slides.forEach(function (s, i) {
        var d = Math.abs(s.offsetLeft + s.offsetWidth / 2 - middle);
        if (d < gap) { gap = d; best = i; }
      });
      return best;
    }

    function mark(i) {
      if (i === current) return;
      current = i;
      slides.forEach(function (s, j) { s.classList.toggle("is-current", j === i); });
      if (count) count.textContent = String(i + 1);
      if (prev) prev.disabled = i === 0;
      if (next) next.disabled = i === slides.length - 1;
    }

    // While the track glides to a slide, the scroll events on the way say
    // nothing about where it is going: ignore them until it gets there (or
    // the person takes over and it settles somewhere else).
    var target = -1, settle = 0;

    function go(i, instant) {
      i = Math.max(0, Math.min(slides.length - 1, i));
      var s = slides[i];
      var left = s.offsetLeft - (track.clientWidth - s.offsetWidth) / 2;
      target = i;
      window.clearTimeout(settle);
      settle = window.setTimeout(function () { target = -1; mark(nearest()); }, still || instant ? 60 : 1000);
      if (track.scrollTo) track.scrollTo({ left: left, behavior: still || instant ? "auto" : "smooth" });
      else track.scrollLeft = left;
      mark(i);
    }

    var queued = false;
    track.addEventListener("scroll", function () {
      if (queued) return;
      queued = true;
      window.requestAnimationFrame(function () {
        queued = false;
        var n = nearest();
        if (target >= 0) {
          if (n !== target) return;
          target = -1;
          window.clearTimeout(settle);
        }
        mark(n);
      });
    }, { passive: true });

    // Where supported, the end of a glide settles it at once.
    track.addEventListener("scrollend", function () {
      target = -1;
      window.clearTimeout(settle);
      mark(nearest());
    });

    if (prev) prev.addEventListener("click", function () { go(current - 1); });
    if (next) next.addEventListener("click", function () { go(current + 1); });
    slides.forEach(function (s, i) {
      s.addEventListener("click", function () { if (i !== current) go(i); });
    });

    if ("IntersectionObserver" in window) {
      new IntersectionObserver(function (entries) {
        visible = entries[0].isIntersecting;
      }, { threshold: 0.4 }).observe(track);
    }

    // Left and right arrows move through the screenshots while the gallery is
    // focused or mostly on screen (and nothing else wants the keys).
    document.addEventListener("keydown", function (e) {
      if (e.defaultPrevented || e.altKey || e.ctrlKey || e.metaKey || e.shiftKey) return;
      if (e.key !== "ArrowLeft" && e.key !== "ArrowRight") return;
      var t = e.target, tag = t && t.tagName;
      if (tag === "INPUT" || tag === "TEXTAREA" || tag === "SELECT" || (t && t.isContentEditable)) return;
      if (!gallery.contains(t) && !visible) return;
      e.preventDefault();
      go(current + (e.key === "ArrowRight" ? 1 : -1));
    });

    var resizing = 0;
    window.addEventListener("resize", function () {
      window.clearTimeout(resizing);
      resizing = window.setTimeout(function () { go(current, true); }, 150);
    });
    mark(nearest());
  }

  if (document.readyState === "loading") document.addEventListener("DOMContentLoaded", start);
  else start();
})();

// How many times the disc has been downloaded (GitHub's own counts, via /api/downloads).
(function () {
  var el = document.querySelector("[data-downloads]");
  if (!el || !window.fetch) return;
  fetch("/api/downloads").then(function (r) { return r.ok ? r.json() : null; }).then(function (d) {
    if (!d || typeof d.iso !== "number" || d.iso < 1) return;
    el.textContent = " · " + d.iso.toLocaleString("en-NZ") + (d.iso === 1 ? " download" : " downloads");
    el.hidden = false;
  }).catch(function () {});
})();
