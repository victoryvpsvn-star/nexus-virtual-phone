/* AURA visual effects: background starfield + holographic stage avatar. */
(function () {
  'use strict';

  function hsl(h, s, l, a) {
    return 'hsla(' + h + ', ' + s + '%, ' + l + '%, ' + a + ')';
  }

  /* ---------- background starfield ---------- */

  var bg = document.getElementById('bg-canvas');
  var bctx = bg.getContext('2d');
  var stars = [];

  function resizeBg() {
    bg.width = window.innerWidth;
    bg.height = window.innerHeight;
    stars = [];
    for (var i = 0; i < 90; i++) {
      stars.push({
        x: Math.random() * bg.width,
        y: Math.random() * bg.height,
        r: Math.random() * 1.6 + 0.4,
        s: Math.random() * 0.25 + 0.05,
        h: Math.random() > 0.5 ? 265 : 190
      });
    }
  }
  window.addEventListener('resize', resizeBg);
  resizeBg();

  function drawBg() {
    bctx.clearRect(0, 0, bg.width, bg.height);
    var g = bctx.createRadialGradient(
      bg.width * 0.3, bg.height * 0.2, 40,
      bg.width * 0.3, bg.height * 0.2, bg.width * 0.7
    );
    g.addColorStop(0, 'rgba(139,92,246,0.10)');
    g.addColorStop(1, 'rgba(7,5,16,0)');
    bctx.fillStyle = g;
    bctx.fillRect(0, 0, bg.width, bg.height);
    for (var i = 0; i < stars.length; i++) {
      var st = stars[i];
      st.y -= st.s;
      if (st.y < -4) st.y = bg.height + 4;
      bctx.beginPath();
      bctx.arc(st.x, st.y, st.r, 0, Math.PI * 2);
      bctx.fillStyle = hsl(st.h, 80, 75, 0.5);
      bctx.fill();
    }
    requestAnimationFrame(drawBg);
  }
  requestAnimationFrame(drawBg);

  /* ---------- hologram avatar ---------- */

  function HoloAvatar(canvas, imgEl) {
    this.c = canvas;
    this.ctx = canvas.getContext('2d');
    this.img = imgEl;
    this.level = 0;
    this.targetLevel = 0;
    this.envelope = null;
    this.envStart = 0;
    this.envDur = 1;
    this.hue = 265;
    this.targetHue = 265;
    this.tilt = 0;
    this.tiltTarget = 0;
    this.particles = [];
    for (var i = 0; i < 26; i++) this.particles.push(this._particle());
    var self = this;
    requestAnimationFrame(function () { self._loop(); });
  }

  HoloAvatar.prototype._particle = function () {
    var R = this.c.width * 0.5;
    return {
      a: Math.random() * Math.PI * 2,
      r: R * (0.3 + Math.random() * 0.65),
      sp: (Math.random() * 0.004 + 0.001) * (Math.random() > 0.5 ? 1 : -1),
      s: Math.random() * 1.8 + 0.6
    };
  };

  HoloAvatar.prototype.setExpression = function (expr) {
    if (!expr) return;
    this.targetHue = (expr.hue !== undefined) ? expr.hue : 265;
    this.tiltTarget = ((expr.tilt || 0) * Math.PI) / 180;
  };

  HoloAvatar.prototype.setEnvelope = function (env, duration) {
    this.envelope = env && env.length ? env : null;
    this.envStart = performance.now();
    this.envDur = (duration || 1) * 1000;
  };

  HoloAvatar.prototype.setLevel = function (l) {
    this.targetLevel = l;
  };

  HoloAvatar.prototype._loop = function () {
    var c = this.c, x = this.ctx, W = c.width, H = c.height, t = performance.now();
    x.clearRect(0, 0, W, H);

    this.hue += (this.targetHue - this.hue) * 0.04;
    this.tilt += (this.tiltTarget - this.tilt) * 0.05;
    this.level += (this.targetLevel - this.level) * 0.25;

    if (this.envelope) {
      var p = (t - this.envStart) / this.envDur;
      if (p >= 1) {
        this.envelope = null;
        this.targetLevel = 0;
      } else {
        var idx = Math.min(this.envelope.length - 1, Math.floor(p * this.envelope.length));
        this.targetLevel = this.envelope[idx];
      }
    } else {
      this.targetLevel *= 0.9;
    }

    var cx = W / 2, cy = H / 2, R = W * 0.48;

    var g = x.createRadialGradient(cx, cy, R * 0.2, cx, cy, R);
    g.addColorStop(0, hsl(this.hue, 70, 55, 0.10 + this.level * 0.14));
    g.addColorStop(1, hsl(this.hue, 70, 55, 0));
    x.fillStyle = g;
    x.fillRect(0, 0, W, H);

    var i, rr, rot;
    for (i = 0; i < 3; i++) {
      rr = R * (0.86 - i * 0.12);
      rot = t * (0.00018 + i * 0.00012) * (i % 2 ? -1 : 1);
      x.save();
      x.translate(cx, cy);
      x.rotate(rot);
      x.strokeStyle = hsl(this.hue + i * 30, 75, 68, 0.5 - i * 0.12);
      x.lineWidth = 1.4;
      x.setLineDash([i === 1 ? 5 : 14, i === 1 ? 9 : 10]);
      x.beginPath();
      x.arc(0, 0, rr, 0, Math.PI * 2);
      x.stroke();
      x.restore();
    }

    x.strokeStyle = hsl(this.hue + 40, 85, 65, 0.75);
    x.lineWidth = 2.2;
    x.beginPath();
    var base = R * 0.68, N = 90, a, w, r, px, py;
    for (i = 0; i <= N; i++) {
      a = (i / N) * Math.PI * 2;
      w = Math.sin(a * 6 + t * 0.004) * this.level * 14 + Math.sin(a * 11 - t * 0.006) * this.level * 8;
      r = base + w;
      px = cx + Math.cos(a) * r;
      py = cy + Math.sin(a) * r;
      if (i === 0) x.moveTo(px, py); else x.lineTo(px, py);
    }
    x.closePath();
    x.stroke();

    for (i = 0; i < this.particles.length; i++) {
      var pt = this.particles[i];
      pt.a += pt.sp;
      px = cx + Math.cos(pt.a) * pt.r;
      py = cy + Math.sin(pt.a) * pt.r * 0.92;
      x.beginPath();
      x.arc(px, py, pt.s, 0, Math.PI * 2);
      x.fillStyle = hsl(this.hue + 50, 80, 72, 0.65);
      x.fill();
    }

    x.save();
    x.translate(cx, cy);
    x.rotate(Math.sin(t * 0.0009) * 0.05 + this.tilt);
    x.translate(-cx, -cy);
    if (this.img && this.img.complete && this.img.naturalWidth) {
      var fr = R * 0.47;
      var fy = Math.sin(t * 0.0012) * 5;
      x.save();
      x.beginPath();
      x.arc(cx, cy, fr, 0, Math.PI * 2);
      x.clip();
      var iw = this.img.naturalWidth, ih = this.img.naturalHeight;
      var side = Math.min(iw, ih);
      var sx = (iw - side) / 2, sy = (ih - side) / 2;
      x.drawImage(this.img, sx, sy, side, side, cx - fr, cy - fr + fy, fr * 2, fr * 2);
      x.restore();
    }
    x.restore();

    var self = this;
    requestAnimationFrame(function () { self._loop(); });
  };

  window.AuraFx = { HoloAvatar: HoloAvatar, hsl: hsl };
})();
