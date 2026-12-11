/*
 * SignalEye — browser simulation (docs/demo.js)
 * Pure JS toy intersection: top-down canvas, 2-phase signal, cars that
 * stop on red, detection boxes, 4-scenario switcher. No network/camera.
 */
"use strict";

/* ---------- DOM refs ---------- */
var canvas = document.getElementById("sim-canvas");
var ctx = canvas ? canvas.getContext("2d") : null;
var els = {
  nsRed: document.getElementById("ns-red"), nsAmber: document.getElementById("ns-amber"),
  nsGreen: document.getElementById("ns-green"), ewRed: document.getElementById("ew-red"),
  ewAmber: document.getElementById("ew-amber"), ewGreen: document.getElementById("ew-green"),
  phaseLabel: document.getElementById("phase-label"),
  phaseCountdown: document.getElementById("phase-countdown"),
  phaseName: document.getElementById("phase-name"),
  feed: document.getElementById("alert-feed"), status: document.getElementById("sim-status")
};

/* ---------- geometry: canvas 720x480, vertical road x 300..420, horizontal y 180..300 ---------- */
var W = 720, H = 480;
var ROAD = { vx0: 300, vx1: 420, hy0: 180, hy1: 300 };
var CENTER_X = 360, CENTER_Y = 240;
/* Lanes (right-hand traffic, straight through): S from north x=385,
 * N from south x=335, E from west y=265, W from east y=215. */
var LANES = {
  S: { axis: "y", lane: 385, dx: 0, dy: 1, group: "NS" },
  N: { axis: "y", lane: 335, dx: 0, dy: -1, group: "NS" },
  E: { axis: "x", lane: 265, dx: 1, dy: 0, group: "EW" },
  W: { axis: "x", lane: 215, dx: -1, dy: 0, group: "EW" }
};
var DIRS = ["S", "N", "E", "W"];
function stopLineFor(car) {
  if (car.dir === "S") return ROAD.hy0 - 8;
  if (car.dir === "N") return ROAD.hy1 + 8;
  if (car.dir === "E") return ROAD.vx0 - 8;
  return ROAD.vx1 + 8;
}
function isNS(dir) { return LANES[dir].group === "NS"; }

/* ---------- signal: NS green, NS amber, ALL RED, EW green, EW amber, ALL RED ---------- */
var PHASES = [
  { name: "NS_GREEN", label: "NS green", dur: 6.0, ns: "green", ew: "red" },
  { name: "NS_AMBER", label: "NS amber", dur: 1.5, ns: "amber", ew: "red" },
  { name: "ALL_RED_TO_EW", label: "All red", dur: 1.0, ns: "red", ew: "red" },
  { name: "EW_GREEN", label: "EW green", dur: 6.0, ns: "red", ew: "green" },
  { name: "EW_AMBER", label: "EW amber", dur: 1.5, ns: "red", ew: "amber" },
  { name: "ALL_RED_TO_NS", label: "All red", dur: 1.0, ns: "red", ew: "red" }
];
var signal = { index: 0, tLeft: PHASES[0].dur };
function currentPhase() { return PHASES[signal.index]; }
function signalForCar(car) { var p = currentPhase(); return isNS(car.dir) ? p.ns : p.ew; }
function setLamp(set, color) {
  set.red.classList.toggle("on", color === "red");
  set.amber.classList.toggle("on", color === "amber");
  set.green.classList.toggle("on", color === "green");
}
var lastCountdownShown = -1;
function updateSignalDom() {
  var p = currentPhase();
  if (els.nsRed) {
    setLamp({ red: els.nsRed, amber: els.nsAmber, green: els.nsGreen }, p.ns);
    setLamp({ red: els.ewRed, amber: els.ewAmber, green: els.ewGreen }, p.ew);
  }
  if (els.phaseLabel) els.phaseLabel.textContent = p.label;
  if (els.phaseName) els.phaseName.textContent = p.name;
  var secs = Math.max(0, Math.ceil(signal.tLeft));
  if (els.phaseCountdown && secs !== lastCountdownShown) {
    els.phaseCountdown.textContent = String(secs);
    lastCountdownShown = secs;
  }
}
function updateSignal(dt) {
  signal.tLeft -= dt;
  while (signal.tLeft <= 0) {
    signal.index = (signal.index + 1) % PHASES.length;
    signal.tLeft += PHASES[signal.index].dur;
  }
  updateSignalDom();
}

/* ---------- helpers ---------- */
var startMs = Date.now();
function clockNow() {
  var s = Math.floor((Date.now() - startMs) / 1000);
  var hh = Math.floor(s / 3600), mm = Math.floor((s % 3600) / 60), ss = s % 60;
  return String(hh).padStart(2, "0") + ":" + String(mm).padStart(2, "0") + ":" + String(ss).padStart(2, "0");
}
function randInt(min, max) { return Math.floor(min + Math.random() * (max - min + 1)); }
function clamp(v, lo, hi) { return Math.max(lo, Math.min(hi, v)); }

/* ---------- cars ---------- */
var CAR_COLORS = ["#b8b0a0", "#7a9bb5", "#a85a4e", "#6d8a6a", "#c2a15a", "#8a8f98", "#5f7fa8"];
var nextCarId = 1;
var cars = [];
function makePlate() {
  var letters = "ABCDEFGHIJKLMNOPQRSTUVWXYZ";
  return "MH12" + letters.charAt(randInt(0, 25)) + letters.charAt(randInt(0, 25)) + String(randInt(1000, 9999));
}
/* opts: {x, y, speed, ignoreSignal, runner, crashTag, plate} */
function createCar(dir, opts) {
  opts = opts || {};
  var lane = LANES[dir];
  var vertical = lane.axis === "y";
  var car = {
    id: nextCarId++, dir: dir,
    x: opts.x !== undefined ? opts.x : (vertical ? lane.lane : (dir === "E" ? -30 : W + 30)),
    y: opts.y !== undefined ? opts.y : (vertical ? (dir === "S" ? -30 : H + 30) : lane.lane),
    w: vertical ? 22 : 36, h: vertical ? 36 : 22,
    speed: 0, baseSpeed: opts.speed || randInt(58, 86),
    color: CAR_COLORS[randInt(0, CAR_COLORS.length - 1)],
    conf: randInt(88, 97), plate: opts.plate || makePlate(),
    ignoreSignal: !!opts.ignoreSignal, runner: !!opts.runner,
    triggered: false, crashTag: opts.crashTag || null, crashed: false,
    angle: 0, passedStop: false
  };
  car.speed = car.baseSpeed;
  return car;
}
function carCoord(car) { return LANES[car.dir].axis === "y" ? car.y : car.x; }
function carHalfAlong(car) { return LANES[car.dir].axis === "y" ? car.h / 2 : car.w / 2; }
function moveSign(car) { var l = LANES[car.dir]; return l.axis === "y" ? l.dy : l.dx; }
/* >0: stop line still ahead; <=0: front bumper has crossed it. */
function distToStopLine(car) {
  var front = carCoord(car) + carHalfAlong(car) * moveSign(car);
  return (stopLineFor(car) - front) * moveSign(car);
}
function laneClearAtSpawn(dir) {
  var lane = LANES[dir];
  for (var i = 0; i < cars.length; i++) {
    if (cars[i].dir !== dir) continue;
    var along = carCoord(cars[i]);
    if (lane.axis === "y" && lane.dy > 0 && along < 80) return false;
    if (lane.axis === "y" && lane.dy < 0 && along > H - 80) return false;
    if (lane.axis === "x" && lane.dx > 0 && along < 80) return false;
    if (lane.axis === "x" && lane.dx < 0 && along > W - 80) return false;
  }
  return true;
}
var spawnTimer = 0;
function trySpawn(dt) {
  spawnTimer -= dt;
  if (spawnTimer > 0) return;
  spawnTimer = scenario === "rush" ? randInt(2, 5) / 10 : randInt(9, 16) / 10;
  var dir = DIRS[randInt(0, 3)];
  if (laneClearAtSpawn(dir)) cars.push(createCar(dir));
}

/* ---------- alert feed ---------- */
function addAlert(kind, title, detail, plate) {
  if (!els.feed) return;
  var card = document.createElement("div");
  card.className = "alert-card alert-" + kind;
  var time = document.createElement("div");
  time.className = "alert-time mono";
  time.textContent = clockNow();
  var titleEl = document.createElement("div");
  titleEl.className = "alert-title";
  titleEl.textContent = title;
  var detailEl = document.createElement("div");
  detailEl.className = "alert-detail";
  detailEl.textContent = detail;
  card.appendChild(time); card.appendChild(titleEl); card.appendChild(detailEl);
  if (plate) {
    var plateEl = document.createElement("div");
    plateEl.className = "alert-plate mono";
    plateEl.textContent = "plate " + plate + " — evidence saved (simulated)";
    card.appendChild(plateEl);
  }
  els.feed.insertBefore(card, els.feed.firstChild);
  while (els.feed.children.length > 9) els.feed.removeChild(els.feed.lastChild);
}

/* ---------- driving: stop on red, queue behind the car ahead ---------- */
function carAhead(car) {
  var best = null, bestGap = Infinity;
  for (var i = 0; i < cars.length; i++) {
    var other = cars[i];
    if (other === car || other.dir !== car.dir) continue;
    var gap = (carCoord(other) - carCoord(car)) * moveSign(car);
    if (gap > 0 && gap < bestGap) { bestGap = gap; best = other; }
  }
  return best;
}
function desiredSpeed(car) {
  if (car.crashed) return 0;
  var want = car.baseSpeed;
  /* stop line (only before crossing, and only if obeying the signal) */
  if (!car.passedStop && distToStopLine(car) <= 0) car.passedStop = true;
  if (!car.ignoreSignal && !car.passedStop && signalForCar(car) !== "green") {
    var d = distToStopLine(car);
    if (d < 90) want = Math.min(want, Math.max(0, (d - 2) * 1.6));
  }
  /* queue behind the vehicle ahead in the same lane */
  var ahead = carAhead(car);
  if (ahead) {
    var gapNow = Math.abs(carCoord(ahead) - carCoord(car)) - carHalfAlong(car) - carHalfAlong(ahead);
    if (gapNow < 46) {
      want = Math.min(want, Math.max(0, (gapNow - 7) * 1.8));
      if (gapNow <= 8) want = Math.min(want, ahead.crashed ? 0 : ahead.speed);
    }
  }
  return clamp(want, 0, car.baseSpeed);
}
function updateCars(dt) {
  for (var i = 0; i < cars.length; i++) {
    var car = cars[i];
    var want = desiredSpeed(car);
    var rate = want < car.speed ? 260 : 120;
    car.speed += clamp(want - car.speed, -rate * dt, rate * dt);
    var lane = LANES[car.dir];
    car.x += lane.dx * car.speed * dt;
    car.y += lane.dy * car.speed * dt;
  }
  cars = cars.filter(function (car) {
    return car.crashed || (car.x > -60 && car.x < W + 60 && car.y > -60 && car.y < H + 60);
  });
}

/* ---------- scenario event checks ---------- */
function checkRunner(car) {
  if (!car.runner || car.triggered || !car.passedStop) return;
  car.triggered = true;
  var approach = car.dir === "E" ? "EW approach (west)" : car.dir === "W" ? "EW approach (east)" : "approach";
  addAlert("violation", "Red-light violation — " + approach,
    "Crossed the stop line on red. (In the real system: photo + clip saved as evidence.)", car.plate);
}
var accidentAlertShown = false;
function checkAccident() {
  if (scenario !== "accident" || accidentAlertShown) return;
  var a = null, b = null;
  for (var i = 0; i < cars.length; i++) {
    if (cars[i].crashTag === "A") a = cars[i];
    if (cars[i].crashTag === "B") b = cars[i];
  }
  if (!a || !b) return;
  var overlap = Math.abs(a.x - b.x) < (a.w + b.w) / 2 - 4 && Math.abs(a.y - b.y) < (a.h + b.h) / 2 - 4;
  var nearCentre = Math.abs((a.x + b.x) / 2 - CENTER_X) < 46 && Math.abs((a.y + b.y) / 2 - CENTER_Y) < 46;
  if (overlap || (nearCentre && Math.abs(a.x - b.x) < 34 && Math.abs(a.y - b.y) < 34)) {
    a.crashed = true; b.crashed = true; a.speed = 0; b.speed = 0;
    a.angle = 0.5; b.angle = -0.35;
    accidentAlertShown = true;
    addAlert("accident", "Accident detected — emergency alert sent with photo (simulated)",
      "Two vehicles met in the middle of the junction and stopped. (In the real system: photo + alert dispatched.)", a.plate);
  }
}

/* ---------- drawing ---------- */
function drawGround() {
  ctx.fillStyle = "#24272e";
  ctx.fillRect(0, 0, W, H);
  ctx.fillStyle = "#20241f";
  ctx.fillRect(0, 0, ROAD.vx0, ROAD.hy0);
  ctx.fillRect(ROAD.vx1, 0, W - ROAD.vx1, ROAD.hy0);
  ctx.fillRect(0, ROAD.hy1, ROAD.vx0, H - ROAD.hy1);
  ctx.fillRect(ROAD.vx1, ROAD.hy1, W - ROAD.vx1, H - ROAD.hy1);
  ctx.fillStyle = "#2e3238";
  ctx.fillRect(ROAD.vx0, 0, ROAD.vx1 - ROAD.vx0, H);
  ctx.fillRect(0, ROAD.hy0, W, ROAD.hy1 - ROAD.hy0);
  ctx.strokeStyle = "#c8cdd4";
  ctx.lineWidth = 2;
  ctx.setLineDash([14, 12]);
  ctx.beginPath();
  ctx.moveTo(CENTER_X, 0); ctx.lineTo(CENTER_X, ROAD.hy0);
  ctx.moveTo(CENTER_X, ROAD.hy1); ctx.lineTo(CENTER_X, H);
  ctx.moveTo(0, CENTER_Y); ctx.lineTo(ROAD.vx0, CENTER_Y);
  ctx.moveTo(ROAD.vx1, CENTER_Y); ctx.lineTo(W, CENTER_Y);
  ctx.stroke();
  ctx.setLineDash([]);
  ctx.fillStyle = "#e8e9eb";
  ctx.fillRect(ROAD.vx0 + 4, ROAD.hy0 - 10, 56, 4);
  ctx.fillRect(ROAD.vx1 - 60, ROAD.hy1 + 6, 56, 4);
  ctx.fillRect(ROAD.vx0 - 10, ROAD.hy0 + 4, 4, 56);
  ctx.fillRect(ROAD.vx1 + 6, ROAD.hy1 - 60, 4, 56);
  ctx.strokeStyle = "#454b54";
  ctx.lineWidth = 1;
  ctx.strokeRect(ROAD.vx0, ROAD.hy0, ROAD.vx1 - ROAD.vx0, ROAD.hy1 - ROAD.hy0);
  ctx.fillStyle = "#7c828b";
  ctx.font = "11px Consolas, monospace";
  ctx.fillText("NORTH", CENTER_X + 8, 16);
  ctx.fillText("SOUTH", CENTER_X + 8, H - 8);
  ctx.fillText("WEST", 8, CENTER_Y - 8);
  ctx.fillText("EAST", W - 38, CENTER_Y - 8);
}
function drawCarBody(car) {
  ctx.save();
  ctx.translate(car.x, car.y);
  if (car.crashed) ctx.rotate(car.angle);
  ctx.fillStyle = "#14161a";
  ctx.fillRect(-car.w / 2 + 1, -car.h / 2 + 2, car.w, car.h);
  ctx.fillStyle = car.color;
  ctx.fillRect(-car.w / 2, -car.h / 2, car.w, car.h);
  ctx.fillStyle = "#2b2f36";
  if (LANES[car.dir].axis === "y") {
    ctx.fillRect(-car.w / 2 + 3, -car.h / 2 + 7, car.w - 6, 6);
    ctx.fillRect(-car.w / 2 + 3, car.h / 2 - 13, car.w - 6, 6);
  } else {
    ctx.fillRect(-car.w / 2 + 7, -car.h / 2 + 3, 6, car.h - 6);
    ctx.fillRect(car.w / 2 - 13, -car.h / 2 + 3, 6, car.h - 6);
  }
  ctx.restore();
}
function drawDetectionBox(car) {
  var pad = 6;
  var x = car.x - car.w / 2 - pad, y = car.y - car.h / 2 - pad;
  var w = car.w + pad * 2, h = car.h + pad * 2;
  var line = car.crashed ? "#e0a800" : "#9fb4c8";
  ctx.strokeStyle = line;
  ctx.lineWidth = 1.5;
  ctx.strokeRect(x, y, w, h);
  var label = "car " + car.conf + "%";
  ctx.font = "11px Consolas, monospace";
  var tw = ctx.measureText(label).width + 8;
  var ly = y - 16;
  if (ly < 0) ly = y + h + 2;
  ctx.fillStyle = "#101215";
  ctx.fillRect(x, ly, tw, 15);
  ctx.strokeStyle = line;
  ctx.lineWidth = 1;
  ctx.strokeRect(x, ly, tw, 15);
  ctx.fillStyle = "#e8e9eb";
  ctx.fillText(label, x + 4, ly + 11);
  if (car.crashed) {
    ctx.strokeStyle = "#d23c2e";
    ctx.lineWidth = 2;
    ctx.beginPath();
    ctx.moveTo(car.x - 8, car.y - 8); ctx.lineTo(car.x + 8, car.y + 8);
    ctx.moveTo(car.x + 8, car.y - 8); ctx.lineTo(car.x - 8, car.y + 8);
    ctx.stroke();
  }
}
function draw() {
  if (!ctx) return;
  drawGround();
  for (var i = 0; i < cars.length; i++) drawCarBody(cars[i]);
  for (var j = 0; j < cars.length; j++) drawDetectionBox(cars[j]);
}

/* ---------- main loop ---------- */
var lastTs = 0;
function frame(ts) {
  var dt = lastTs ? Math.min(0.05, (ts - lastTs) / 1000) : 0.016;
  lastTs = ts;
  updateSignal(dt);
  if (scenario === "normal" || scenario === "rush" || scenario === "redlight") trySpawn(dt);
  updateCars(dt);
  for (var i = 0; i < cars.length; i++) checkRunner(cars[i]);
  checkAccident();
  draw();
  requestAnimationFrame(frame);
}

/* ---------- scenarios ---------- */
var scenario = "normal";
var SCENARIO_STATUS = {
  normal: "scenario: normal — cars obey the signal, phases alternate NS / EW.",
  redlight: "scenario: red-light runner — one EW car ignores red; watch the feed for the evidence alert.",
  accident: "scenario: accident — two cars meet in the middle and stop; in the real system an emergency alert is sent with a photo (simulated here).",
  rush: "scenario: rush queue — heavy flow on every approach, queues form at red lights."
};
function setScenario(name) {
  scenario = name;
  accidentAlertShown = false;
  cars = [];
  spawnTimer = 0.2;
  var buttons = document.querySelectorAll(".scenario-btn");
  for (var i = 0; i < buttons.length; i++) {
    buttons[i].classList.toggle("active", buttons[i].getAttribute("data-scenario") === name);
  }
  if (els.status) els.status.textContent = SCENARIO_STATUS[name] || SCENARIO_STATUS.normal;
  if (name === "normal") {
    signal.index = 0; signal.tLeft = PHASES[0].dur;
    cars.push(createCar("S", { y: 60 }));
    cars.push(createCar("N", { y: 400 }));
    cars.push(createCar("E", { x: 90 }));
  } else if (name === "redlight") {
    /* Hold NS green so EW is red when the runner arrives. */
    signal.index = 0; signal.tLeft = 10;
    cars.push(createCar("S", { y: 40 }));
    cars.push(createCar("N", { y: 420 }));
    cars.push(createCar("E", { x: 30, speed: 92, ignoreSignal: true, runner: true, plate: "MH12AB1234" }));
  } else if (name === "accident") {
    signal.index = 0; signal.tLeft = 8;
    /* A (from south, x=335) and B (from west, y=265) reach (335,265) together. */
    cars.push(createCar("N", { y: 438, speed: 62, ignoreSignal: true, crashTag: "A" }));
    cars.push(createCar("E", { x: 118, speed: 78, ignoreSignal: true, crashTag: "B" }));
  } else if (name === "rush") {
    signal.index = 0; signal.tLeft = PHASES[0].dur;
    var spots = [["S", 40], ["S", 130], ["N", 430], ["N", 350], ["E", 60], ["E", 150], ["W", 660], ["W", 580]];
    for (i = 0; i < spots.length; i++) {
      var dir = spots[i][0];
      var c = createCar(dir);
      if (LANES[dir].axis === "y") { c.y = spots[i][1]; c.x = LANES[dir].lane; }
      else { c.x = spots[i][1]; c.y = LANES[dir].lane; }
      cars.push(c);
    }
    spawnTimer = 0.3;
  }
  updateSignalDom();
}

/* ---------- scenario + copy buttons ---------- */
var scenarioButtons = document.querySelectorAll(".scenario-btn");
for (var b = 0; b < scenarioButtons.length; b++) {
  (function (btn) {
    btn.addEventListener("click", function () { setScenario(btn.getAttribute("data-scenario")); });
  })(scenarioButtons[b]);
}
var copyButtons = document.querySelectorAll(".copy-btn");
for (var ci = 0; ci < copyButtons.length; ci++) {
  (function (btn) {
    btn.addEventListener("click", function () {
      var text = btn.getAttribute("data-copy") || "";
      var done = function () {
        var old = btn.textContent;
        btn.textContent = "Copied";
        setTimeout(function () { btn.textContent = old; }, 1600);
      };
      if (navigator.clipboard && navigator.clipboard.writeText) navigator.clipboard.writeText(text).then(done, done);
      else done();
    });
  })(copyButtons[ci]);
}

/* ---------- init ---------- */
if (ctx) {
  setScenario("normal");
  requestAnimationFrame(frame);
}
