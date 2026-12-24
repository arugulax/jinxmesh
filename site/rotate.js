// The picture at the top steps through five screens by itself, and by the arrows and the dots. It waits
// while the pointer or the keyboard focus is on it.
(function () {
  var box = document.getElementById('rotate'); if (!box) return;
  var frames = box.querySelectorAll('.frames img'), dots = box.querySelectorAll('#rotate-dots i');
  var caption = document.getElementById('rotate-caption'), at = 0, paused = false;
  function show(n) {
    at = (n + frames.length) % frames.length;
    frames.forEach(function (img, i) { img.hidden = i !== at; });
    dots.forEach(function (dot, i) { dot.classList.toggle('on', i === at); });
    caption.textContent = frames[at].dataset.caption;
  }
  dots.forEach(function (dot, i) { dot.addEventListener('click', function () { show(i); }); });
  document.getElementById('rotate-prev').addEventListener('click', function () { show(at - 1); });
  document.getElementById('rotate-next').addEventListener('click', function () { show(at + 1); });
  ['mouseenter', 'focusin'].forEach(function (e) { box.addEventListener(e, function () { paused = true; }); });
  ['mouseleave', 'focusout'].forEach(function (e) { box.addEventListener(e, function () { paused = false; }); });
  show(0);
  // with "reduce motion" set the pictures still change, but without the fade and more slowly
  var calm = window.matchMedia('(prefers-reduced-motion: reduce)').matches;
  setInterval(function () { if (!paused && !document.hidden) show(at + 1); }, calm ? 7000 : 4000);
})();
