/* SignalEye console — vanilla JS, polls /api/state (1s) and /api/events (2s). */
(function () {
  "use strict";

  // Dashboard token (when server requires one): open the page as
  // /?token=YOUR_TOKEN once; it is kept in sessionStorage and sent as a
  // header on API calls and as ?token= on the MJPEG <img> stream.
  var TOKEN = "";
  try {
    var q = new URLSearchParams(location.search).get("token");
    if (q) {
      sessionStorage.setItem("signaleye_token", q);
      // Scrub the token from the address bar/history (audit: URL hygiene).
      var clean = new URL(location.href);
      clean.searchParams.delete("token");
      history.replaceState({}, "", clean.toString());
    }
    TOKEN = sessionStorage.getItem("signaleye_token") || "";
  } catch (e) { /* private mode: no token */ }
  function apiHeaders(extra) {
    var h = { "Content-Type": "application/json" };
    if (TOKEN) h["X-Dashboard-Token"] = TOKEN;
    if (extra) for (var k in extra) h[k] = extra[k];
    return h;
  }
  function streamSrc() {
    return TOKEN ? "/stream.mjpg?token=" + encodeURIComponent(TOKEN) : "/stream.mjpg";
  }

  var $ = function (sel) { return document.querySelector(sel); };

  var els = {
    modeBadge: $("#modeBadge"),
    topFps: $("#topFps"),
    clock: $("#clockNow"),
    connDot: $("#connDot"),
    connText: $("#connText"),
    streamImg: $("#streamImg"),
    streamOverlay: $("#streamOverlay"),
    overlayCamSource: $("#overlayCamSource"),
    overlayPhase: $("#overlayPhase"),
    phaseLabel: $("#phaseLabel"),
    phaseName: $("#phaseName"),
    countdownText: $("#countdownText"),
    countdownFill: $("#countdownFill"),
    countdownTrack: $("#countdownTrack"),
    countNs: $("#countNs"),
    countEw: $("#countEw"),
    countPed: $("#countPed"),
    countQueue: $("#countQueue"),
    nsStateLabel: $("#nsStateLabel"),
    ewStateLabel: $("#ewStateLabel"),
    eventsList: $("#eventsList"),
    eventsMeta: $("#eventsMeta"),
    scenarioMeta: $("#scenarioMeta"),
    stCamera: $("#stCamera"),
    stDetector: $("#stDetector"),
    stInference: $("#stInference"),
    stUptime: $("#stUptime"),
    stEvents: $("#stEvents"),
    stAlerts: $("#stAlerts")
  };

  var heads = {
    ns: document.querySelector('[data-axis="ns"]'),
    ew: document.querySelector('[data-axis="ew"]')
  };

  var PHASE_LABELS = {
    NS_GREEN: "NS GREEN",
    NS_YELLOW: "NS YELLOW",
    ALL_RED_TO_EW: "ALL RED \u2192 EW",
    EW_GREEN: "EW GREEN",
    EW_YELLOW: "EW YELLOW",
    ALL_RED_TO_NS: "ALL RED \u2192 NS",
    MANUAL: "MANUAL HOLD",
    EMERGENCY: "EMERGENCY"
  };

  var LAMP_TEXT = { G: "GREEN", Y: "YELLOW", R: "RED" };
  var LAMP_CLASS = { G: "is-green", Y: "is-amber", R: "is-red" };

  /* ---------------- helpers ---------------- */

  function isNum(v) { return typeof v === "number" && isFinite(v); }

  function fmtUptime(s) {
    if (!isNum(s)) return "\u2014";
    s = Math.max(0, Math.floor(s));
    var h = Math.floor(s / 3600);
    var m = Math.floor((s % 3600) / 60);
    var sec = s % 60;
    function pad(n) { return (n < 10 ? "0" : "") + n; }
    return h > 0 ? h + ":" + pad(m) + ":" + pad(sec) : pad(m) + ":" + pad(sec);
  }

  function escapeHtml(str) {
    return String(str == null ? "" : str)
      .replace(/&/g, "&amp;")
      .replace(/</g, "&lt;")
      .replace(/>/g, "&gt;")
      .replace(/"/g, "&quot;");
  }

  /* Evidence paths arrive as "evidence/evt_0001.jpg"; served at /evidence/<name>. */
  function evidenceUrl(p) {
    if (!p) return "";
    p = String(p);
    var url;
    if (/^https?:\/\//i.test(p) || p.charAt(0) === "/") {
      url = p;
      // Token only ever goes to SAME-ORIGIN paths (audit NEW-5): never leak
      // the dashboard token to an absolute/external evidence URL.
      if (TOKEN && /^https?:\/\//i.test(p)) {
        try { if (new URL(p).origin !== location.origin) return url; } catch (e) { return url; }
      }
    } else if (p.indexOf("evidence/") === 0) url = "/" + p;
    else url = "/evidence/" + p;
    return TOKEN && url.indexOf("://") === -1 ? url + (url.indexOf("?") >= 0 ? "&" : "?") + "token=" + encodeURIComponent(TOKEN) : url;
  }

  function fmtEventTime(raw) {
    if (!raw) return "";
    var d = new Date(raw);
    if (isNaN(d.getTime())) return String(raw);
    function pad(n) { return (n < 10 ? "0" : "") + n; }
    return pad(d.getHours()) + ":" + pad(d.getMinutes()) + ":" + pad(d.getSeconds());
  }

  /* ---------------- signal heads ---------------- */

  function setHead(axis, code, labelEl) {
    var head = heads[axis];
    if (head) {
      var lamps = head.querySelectorAll(".lamp");
      for (var i = 0; i < lamps.length; i++) {
        var on = lamps[i].getAttribute("data-lamp") === code;
        if (on) lamps[i].classList.add("lit");
        else lamps[i].classList.remove("lit");
      }
      head.setAttribute("aria-label",
        (axis === "ns" ? "North\u2013South" : "East\u2013West") + " signal: " +
        (LAMP_TEXT[code] || "unknown"));
    }
    if (labelEl) {
      labelEl.textContent = LAMP_TEXT[code] || "\u2014";
      labelEl.className = "signal-state mono " + (LAMP_CLASS[code] || "");
    }
  }

  /* ---------------- countdown bar ---------------- */

  var countdownPhase = null;
  var countdownMax = 0;

  function updateCountdown(state) {
    var cd = state.countdown_s;
    var phase = state.phase || "";
    if (phase !== countdownPhase) {
      countdownPhase = phase;
      countdownMax = isNum(cd) ? cd : 0;
    }
    if (!isNum(cd)) {
      els.countdownText.textContent = "\u2014";
      els.countdownFill.style.width = "0%";
      els.countdownFill.className = "countdown-fill";
      els.countdownTrack.setAttribute("aria-valuenow", "0");
      return;
    }
    if (cd > countdownMax) countdownMax = cd;
    var pct = countdownMax > 0 ? Math.max(0, Math.min(100, (cd / countdownMax) * 100)) : 0;
    els.countdownFill.style.width = pct.toFixed(1) + "%";
    els.countdownFill.className = "countdown-fill" +
      (cd <= 3 ? " is-red" : cd <= 6 ? " is-amber" : "");
    els.countdownText.textContent = cd.toFixed(1) + " s";
    els.countdownTrack.setAttribute("aria-valuenow", String(Math.round(pct)));
  }

  /* Queue is not in every state payload shape — read defensively, else dash. */
  function queueValue(state) {
    if (isNum(state.queue)) return state.queue;
    if (isNum(state.queue_total)) return state.queue_total;
    if (isNum(state.ns_queue) && isNum(state.ew_queue)) return state.ns_queue + state.ew_queue;
    if (isNum(state.queue_ns) && isNum(state.queue_ew)) return state.queue_ns + state.queue_ew;
    if (isNum(state.ns_queue)) return state.ns_queue;
    if (isNum(state.ew_queue)) return state.ew_queue;
    return null;
  }

  /* ---------------- state polling ---------------- */

  function setConn(ok) {
    els.connDot.className = "conn-dot " + (ok ? "online" : "offline");
    els.connText.textContent = ok ? "API" : "API OFFLINE";
  }

  var SCENARIO_BY_ACTION = {
    scenario_normal: "normal",
    scenario_redlight: "redlight",
    scenario_accident: "accident",
    scenario_queue: "queue"
  };

  function renderState(state) {
    if (!state || typeof state !== "object") return;

    /* top bar */
    var mode = String(state.mode || "\u2014").toUpperCase();
    els.modeBadge.textContent = mode;
    els.modeBadge.className = "mode-badge mode-" + mode.toLowerCase();
    els.topFps.textContent = isNum(state.fps) ? state.fps.toFixed(1) : "\u2014";

    /* camera overlay + phase */
    var phaseLabel = PHASE_LABELS[state.phase] || String(state.phase || "\u2014");
    els.overlayPhase.textContent = phaseLabel;
    els.phaseLabel.textContent = phaseLabel;
    els.phaseName.textContent = phaseLabel;
    if (state.camera) els.overlayCamSource.textContent = "CAM 01 \u00b7 " + state.camera;

    /* signal heads */
    setHead("ns", state.ns, els.nsStateLabel);
    setHead("ew", state.ew, els.ewStateLabel);

    /* counts */
    els.countNs.textContent = isNum(state.ns_vehicles) ? state.ns_vehicles : "\u2014";
    els.countEw.textContent = isNum(state.ew_vehicles) ? state.ew_vehicles : "\u2014";
    els.countPed.textContent = isNum(state.pedestrians) ? state.pedestrians : "\u2014";
    var q = queueValue(state);
    els.countQueue.textContent = q === null ? "\u2014" : q;

    updateCountdown(state);

    /* bottom status strip */
    els.stCamera.textContent = state.camera || "\u2014";
    els.stDetector.textContent = state.detector || "\u2014";
    els.stInference.textContent = isNum(state.inference_ms)
      ? Math.round(state.inference_ms) + " ms" : "\u2014";
    els.stUptime.textContent = fmtUptime(state.uptime_s);
    els.stEvents.textContent = isNum(state.events_total) ? state.events_total : "\u2014";
    els.stAlerts.textContent = isNum(state.alerts_sent) ? state.alerts_sent : "\u2014";

    /* scenario buttons: only meaningful with the simulator */
    var isSim = mode === "SIM" || String(state.camera || "").toUpperCase() === "SIM";
    var scenarioBtns = document.querySelectorAll(".scenario-btn");
    for (var i = 0; i < scenarioBtns.length; i++) {
      scenarioBtns[i].disabled = !isSim;
      var sc = SCENARIO_BY_ACTION[scenarioBtns[i].getAttribute("data-action")];
      if (sc && String(state.scenario || "") === sc) scenarioBtns[i].classList.add("is-active");
      else scenarioBtns[i].classList.remove("is-active");
    }
    els.scenarioMeta.textContent = isSim
      ? "ACTIVE: " + String(state.scenario || "\u2014").toUpperCase()
      : "SIM ONLY";

    /* active-control highlight */
    setActive("auto", mode === "AI");
    setActive("manual_ns", mode === "MANUAL" && String(state.phase || "").indexOf("NS") === 0);
    setActive("manual_ew", mode === "MANUAL" && String(state.phase || "").indexOf("EW") === 0);
    setActive("emergency", mode === "EMERGENCY" || state.phase === "EMERGENCY");
  }

  function setActive(action, on) {
    var btn = document.querySelector('[data-action="' + action + '"]');
    if (btn) btn.classList.toggle("is-active", !!on);
  }

  var stateInFlight = false;
  function pollState() {
    if (stateInFlight) return;  // audit L12: never stack overlapping polls
    stateInFlight = true;
    fetch("/api/state", { cache: "no-store", headers: apiHeaders() })
      .then(function (r) {
        if (!r.ok) throw new Error("HTTP " + r.status);
        return r.json();
      })
      .then(function (state) {
        setConn(true);
        renderState(state);
      })
      .catch(function (e) {
        if (TOKEN && String(e && e.message || e).indexOf("401") >= 0) {
          try { sessionStorage.removeItem("signaleye_token"); } catch (err) {}
          TOKEN = "";
          streamSrc && els.streamImg && (els.streamImg.src = streamSrc());
        }
        setConn(false);
      })
      .then(function () { stateInFlight = false; }, function () { stateInFlight = false; });
  }

  /* ---------------- events polling ---------------- */

  var EVENT_META = {
    RED_LIGHT:   { cls: "event-redlight",   icon: "i-signal",  label: "RED LIGHT" },
    ACCIDENT:    { cls: "event-accident",   icon: "i-alert",   label: "ACCIDENT" },
    PEDESTRIAN:  { cls: "event-pedestrian", icon: "i-person",  label: "PEDESTRIAN" },
    INFO:        { cls: "event-info",       icon: "i-info",    label: "INFO" }
  };

  var lastEventsSig = "";

  function renderEvents(events) {
    if (!Array.isArray(events)) return;
    var sig = events.map(function (e) {
      return [e.id, e.time, e.type, e.plate, e.description, e.image, e.clip, e.confidence].join("|");
    }).join(";;");
    if (sig === lastEventsSig) return;
    lastEventsSig = sig;

    els.eventsMeta.textContent = events.length + " RECORDED";

    if (events.length === 0) {
      els.eventsList.innerHTML = '<li class="events-empty">No events recorded.</li>';
      return;
    }

    var html = "";
    for (var i = 0; i < events.length; i++) {
      var e = events[i];
      var meta = EVENT_META[e.type] || EVENT_META.INFO;
      var imgUrl = evidenceUrl(e.image);
      var clipUrl = evidenceUrl(e.clip);

      html += '<li class="event-item ' + meta.cls + '">'
        + '<span class="event-icon"><svg class="icon"><use href="#' + meta.icon + '"/></svg></span>'
        + '<div class="event-body">'
        +   '<div class="event-top">'
        +     '<span class="event-type">' + escapeHtml(meta.label) + '</span>'
        +     '<span class="event-time mono" title="' + escapeHtml(e.time || "") + '">'
        +       escapeHtml(fmtEventTime(e.time)) + '</span>'
        +   '</div>'
        +   (e.description
              ? '<div class="event-desc">' + escapeHtml(e.description) + '</div>' : '');

      var metaHtml = "";
      if (e.plate) {
        metaHtml += '<span class="plate-chip"><svg class="icon"><use href="#i-plate"/></svg>'
          + escapeHtml(e.plate) + '</span>';
      }
      if (isNum(e.confidence) && e.confidence > 0) {
        var conf = e.confidence <= 1 ? Math.round(e.confidence * 100) + "%" : Math.round(e.confidence) + "%";
        metaHtml += '<span class="event-conf mono">' + conf + ' conf</span>';
      }
      var links = "";
      if (imgUrl) {
        links += '<a href="' + escapeHtml(imgUrl) + '" target="_blank" rel="noopener">'
          + '<svg class="icon"><use href="#i-image"/></svg>Image</a>';
      }
      if (clipUrl) {
        links += '<a href="' + escapeHtml(clipUrl) + '" download>'
          + '<svg class="icon"><use href="#i-download"/></svg>Clip</a>';
      }
      if (links) metaHtml += '<span class="event-links">' + links + '</span>';
      if (metaHtml) html += '<div class="event-meta">' + metaHtml + '</div>';

      html += '</div>';
      if (imgUrl) {
        html += '<a class="event-thumb-link" href="' + escapeHtml(imgUrl)
          + '" target="_blank" rel="noopener" title="Open evidence image">'
          + '<img class="event-thumb" src="' + escapeHtml(imgUrl)
          + '" alt="Evidence for event ' + escapeHtml(e.id != null ? e.id : "") + '" loading="lazy"></a>';
      }
      html += '</li>';
    }
    els.eventsList.innerHTML = html;
  }

  var eventsInFlight = false;
  function pollEvents() {
    if (eventsInFlight) return;
    eventsInFlight = true;
    fetch("/api/events", { cache: "no-store", headers: apiHeaders() })
      .then(function (r) {
        if (!r.ok) throw new Error("HTTP " + r.status);
        return r.json();
      })
      .then(renderEvents)
      .catch(function () { /* keep last rendered list */ })
      .then(function () { eventsInFlight = false; }, function () { eventsInFlight = false; });
  }

  /* ---------------- controls ---------------- */

  function postControl(action) {
    fetch("/api/control", {
      method: "POST",
      headers: apiHeaders(),
      body: JSON.stringify({ action: action })
    })
      .then(function () { pollState(); })
      .catch(function () { pollState(); });
  }

  var controlBtns = document.querySelectorAll("[data-action]");
  for (var i = 0; i < controlBtns.length; i++) {
    controlBtns[i].addEventListener("click", function () {
      postControl(this.getAttribute("data-action"));
    });
  }

  /* ---------------- stream reconnect ---------------- */

  var streamTimer = null;

  function scheduleStreamRetry() {
    if (streamTimer) return;
    els.streamOverlay.hidden = false;
    streamTimer = setTimeout(function () {
      streamTimer = null;
      els.streamImg.src = streamSrc() + (TOKEN ? "&" : "?") + "t=" + Date.now();
    }, 2000);
  }

  els.streamImg.addEventListener("error", scheduleStreamRetry);
  els.streamImg.addEventListener("load", function () {
    if (streamTimer) { clearTimeout(streamTimer); streamTimer = null; }
    els.streamOverlay.hidden = true;
  });

  /* ---------------- clock ---------------- */

  function tickClock() {
    var d = new Date();
    function pad(n) { return (n < 10 ? "0" : "") + n; }
    els.clock.textContent =
      pad(d.getHours()) + ":" + pad(d.getMinutes()) + ":" + pad(d.getSeconds());
  }

  /* ---------------- go ---------------- */

  if (TOKEN && els.streamImg) els.streamImg.src = streamSrc();  // first paint already authed
  tickClock();
  setInterval(tickClock, 1000);

  pollState();
  pollEvents();
  setInterval(pollState, 1000);
  setInterval(pollEvents, 2000);
})();
