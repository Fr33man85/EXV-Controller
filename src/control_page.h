#pragma once

#include <Arduino.h>

const char CONTROL_PAGE[] PROGMEM = R"HTML(
<!doctype html>
<html lang="de">
<head>
  <meta charset="utf-8">
  <meta name="viewport" content="width=device-width, initial-scale=1">
  <meta name="theme-color" content="#17212b">
  <title>EXV Controller</title>
  <style>
    :root { color-scheme: dark; font-family: system-ui, sans-serif; background: #101820; color: #eef4f7; }
    body { margin: 0 auto; max-width: 620px; padding: 18px; }
    h1 { font-size: 1.5rem; margin: 0 0 16px; }
    h2 { font-size: 1.1rem; margin: 0 0 12px; }
    section { background: #1b2833; border-radius: 12px; padding: 16px; margin: 14px 0; }
    label { display: block; margin: 10px 0 5px; color: #cad7df; }
    input, select, button { box-sizing: border-box; width: 100%; padding: 12px; border-radius: 8px; border: 1px solid #536474; font: inherit; }
    input, select { background: #101820; color: #eef4f7; }
    button { border: 0; background: #1687d9; color: white; font-weight: 650; margin-top: 12px; }
    button.secondary { background: #425563; }
    button.danger { background: #bf3d45; }
    button:disabled { opacity: .45; }
    .grid { display: grid; grid-template-columns: 1fr 1fr; gap: 10px; }
    .status { display: grid; grid-template-columns: 1fr 1fr; gap: 10px; }
    .tile { background: #101820; border-radius: 8px; padding: 12px; }
    .tile small { display: block; color: #a9bac5; margin-bottom: 4px; }
    .notice { border-left: 4px solid #e8a33a; }
    .error { color: #ff8585; min-height: 1.2em; }
    .muted { color: #a9bac5; font-size: .9rem; }
    .hidden { display: none; }
    input[type=range] { padding: 0; accent-color: #1687d9; }
    @media (max-width: 420px) { body { padding: 12px; } .grid { grid-template-columns: 1fr; } }
  </style>
</head>
<body>
  <h1>EXV Controller</h1>
  <p id="connection" class="muted">Verbinde mit dem Regler ...</p>

  <section id="safety" class="notice hidden">
    <h2>Sicherheitshinweis</h2>
    <p>Ventil nicht bei aktiviertem Treiber an- oder abstecken. Den Hinweis am Regler mit dem Encoder oder hier im Web bestätigen.</p>
    <button id="acknowledgeSafety">Habe verstanden</button>
  </section>

  <section id="hotspot" class="hidden">
    <h2>Hotspot-Daten</h2>
    <p>WLAN: <strong id="hotspotSsid"></strong><br>
       Passwort: <strong id="hotspotPassword"></strong><br>
       Webseite: <a id="hotspotUrl" href="#"></a></p>
    <button id="acknowledgeHotspot">Weiter</button>
  </section>

  <section id="selection" class="hidden">
    <h2>Ventil auswählen</h2>
    <label for="valve">Ventilprofil</label>
    <select id="valve"></select>
    <button id="selectValve">Profil verwenden und Referenzfahrt starten</button>
    <p class="muted">Eigene Profile bleiben lokal in diesem Browser gespeichert.</p>
  </section>

  <section id="profileEditor" class="hidden">
    <h2>Eigenes Ventilprofil</h2>
    <label for="profileName">Name</label>
    <input id="profileName" maxlength="16" autocomplete="off" placeholder="z. B. Mein Ventil">
    <div class="grid">
      <div><label for="runCurrent">Phasenstrom RMS (mA)</label><input id="runCurrent" type="number" min="10" max="1500" value="100"></div>
      <div><label for="holdPercent">Haltestrom (%)</label><input id="holdPercent" type="number" min="0" max="100" value="50"></div>
      <div><label for="usableSteps">Nutzbare Vollschritte</label><input id="usableSteps" type="number" min="1" max="50000" value="1000"></div>
      <div><label for="homingSteps">Referenzschritte (plus 10)</label><input id="homingSteps" type="number" min="1" max="55000" value="1100"></div>
      <div><label for="stepRate">Schrittrate (Vollschritte/s)</label><input id="stepRate" type="number" min="10" max="1000" value="300"></div>
    </div>
    <button id="saveProfile" class="secondary">Profil lokal speichern</button>
  </section>

  <section id="controls" class="hidden">
    <h2 id="activeValve">Ventil</h2>
    <div class="status">
      <div class="tile"><small>Status</small><span id="motion">-</span></div>
      <div class="tile"><small>Position (Open-Loop)</small><span id="position">-</span></div>
      <div class="tile"><small>Schritte</small><span id="steps">-</span></div>
      <div class="tile"><small>Treiberfehler</small><span id="fault">Keiner</span></div>
    </div>
    <label for="target">Zielposition: <strong><span id="targetValue">0</span>%</strong></label>
    <input id="target" type="range" min="0" max="100" value="0">
    <button id="move">Zur Zielposition fahren</button>
    <div class="grid">
      <button id="stop" class="danger">Fahrt abbrechen</button>
      <button id="home" class="secondary">Homing starten</button>
    </div>
    <button id="reselect" class="secondary">Ventil neu wählen</button>
  </section>
  <p id="error" class="error" role="status"></p>

  <script>
    const $ = (id) => document.getElementById(id);
    const presets = [
      { id: "EX4", label: "EX4-6" },
      { id: "EX7", label: "EX7" },
      { id: "EX8", label: "EX8" },
      { id: "ETS25", label: "ETS25" }
    ];
    let currentStatus = null;
    let networkErrorMessage = "";
    let targetDirty = false;

    function profiles() {
      const value = localStorage.getItem("exv-profiles");
      const saved = value ? JSON.parse(value) : [];
      if (!Array.isArray(saved)) throw new Error("Gespeicherte Ventilprofile sind ungültig.");
      return saved;
    }

    function renderProfiles() {
      const select = $("valve");
      select.replaceChildren();
      presets.forEach((profile) => {
        const option = document.createElement("option");
        option.value = profile.id;
        option.textContent = profile.label;
        select.append(option);
      });
      try {
        profiles().forEach((profile, index) => {
          const option = document.createElement("option");
          option.value = "custom:" + index;
          option.textContent = profile.name + " (eigenes Profil)";
          select.append(option);
        });
      } catch (error) { $("error").textContent = error.message; }
    }

    async function post(path, values = {}) {
      const response = await fetch(path, {
        method: "POST",
        headers: { "Content-Type": "application/x-www-form-urlencoded" },
        body: new URLSearchParams(values)
      });
      const result = await response.json();
      if (!response.ok) throw new Error(result.error || "Anfrage fehlgeschlagen");
      return result;
    }

    async function refresh() {
      try {
        const response = await fetch("/api/status", { cache: "no-store" });
        if (!response.ok) throw new Error("Status nicht verfügbar");
        currentStatus = await response.json();
        $("connection").textContent = "Verbunden mit " + currentStatus.ssid + " (" + currentStatus.ip + ")";
        $("safety").classList.toggle("hidden", currentStatus.stage !== "safety");
        $("hotspot").classList.toggle("hidden", currentStatus.stage !== "hotspot");
        $("selection").classList.toggle("hidden", currentStatus.stage !== "select");
        $("profileEditor").classList.toggle("hidden", currentStatus.stage !== "select");
        $("controls").classList.toggle("hidden", currentStatus.stage !== "ready");
        $("hotspotSsid").textContent = currentStatus.ssid;
        $("hotspotPassword").textContent = currentStatus.password;
        $("hotspotUrl").textContent = "http://" + currentStatus.domain + "/";
        $("hotspotUrl").href = "http://" + currentStatus.domain + "/";
        if (currentStatus.stage === "ready") {
          $("activeValve").textContent = currentStatus.valve;
          $("motion").textContent = currentStatus.motion;
          $("steps").textContent = currentStatus.actualSteps + " / " + currentStatus.steps;
          const percent = currentStatus.steps ? Math.round(currentStatus.actualSteps * 100 / currentStatus.steps) : 0;
          $("position").textContent = percent + "%";
          $("fault").textContent = currentStatus.fault ? "Fehler" : "Keiner";
          if (!targetDirty) {
            $("target").value = currentStatus.targetPercent;
            $("targetValue").textContent = currentStatus.targetPercent;
          }
          $("stop").disabled = currentStatus.motion !== "moving";
          $("move").disabled = currentStatus.motion !== "idle" || currentStatus.fault;
          $("home").disabled = currentStatus.motion !== "idle" || currentStatus.fault;
          $("reselect").disabled = currentStatus.motion !== "idle";
        }
        if (networkErrorMessage && $("error").textContent === networkErrorMessage) $("error").textContent = "";
        networkErrorMessage = "";
      } catch (error) {
        $("connection").textContent = "Keine Verbindung zum Regler";
        networkErrorMessage = error.message;
        $("error").textContent = networkErrorMessage;
      }
    }

    $("target").addEventListener("pointerdown", () => { targetDirty = true; });
    $("target").addEventListener("touchstart", () => { targetDirty = true; }, { passive: true });
    $("target").addEventListener("input", () => {
      targetDirty = true;
      $("targetValue").textContent = $("target").value;
    });
    async function acknowledgeStartup() {
      try { await post("/api/acknowledge"); await refresh(); }
      catch (error) { $("error").textContent = error.message; }
    }
    $("acknowledgeSafety").addEventListener("click", acknowledgeStartup);
    $("acknowledgeHotspot").addEventListener("click", acknowledgeStartup);
    $("saveProfile").addEventListener("click", () => {
      try {
        const profile = {
          name: $("profileName").value.trim(),
          runCurrent: Number($("runCurrent").value),
          holdPercent: Number($("holdPercent").value),
          steps: Number($("usableSteps").value),
          homingSteps: Number($("homingSteps").value),
          rate: Number($("stepRate").value)
        };
        if (!profile.name || !/^[a-zA-Z0-9 _-]{1,16}$/.test(profile.name)) throw new Error("Name: 1-16 Buchstaben, Zahlen, Leerzeichen, _ oder -.");
        if (!Number.isInteger(profile.runCurrent) || profile.runCurrent < 10 || profile.runCurrent > 1500) throw new Error("Phasenstrom muss zwischen 10 und 1500 mA liegen.");
        if (!Number.isInteger(profile.holdPercent) || profile.holdPercent < 0 || profile.holdPercent > 100) throw new Error("Haltestrom muss zwischen 0 und 100 % liegen.");
        if (!Number.isInteger(profile.steps) || profile.steps < 1 || profile.steps > 50000) throw new Error("Nutzschritte müssen zwischen 1 und 50000 liegen.");
        if (!Number.isInteger(profile.homingSteps) || profile.homingSteps < profile.steps || profile.homingSteps > 55000) throw new Error("Referenzschritte müssen mindestens den Nutzschritten entsprechen und höchstens 55000 sein.");
        if (!Number.isInteger(profile.rate) || profile.rate < 10 || profile.rate > 1000) throw new Error("Schrittrate muss zwischen 10 und 1000 Vollschritten/s liegen.");
        const saved = profiles();
        const existing = saved.findIndex((entry) => entry.name === profile.name);
        if (existing >= 0) saved[existing] = profile;
        else saved.push(profile);
        localStorage.setItem("exv-profiles", JSON.stringify(saved));
        renderProfiles();
        $("valve").value = "custom:" + saved.findIndex((entry) => entry.name === profile.name);
        $("error").textContent = "Profil lokal gespeichert.";
      } catch (error) {
        $("error").textContent = error.message;
      }
    });

    $("selectValve").addEventListener("click", async () => {
      try {
        const value = $("valve").value;
        if (value.startsWith("custom:")) {
          const profile = profiles()[Number(value.substring(7))];
          if (!profile) throw new Error("Eigenes Profil nicht gefunden.");
          await post("/api/custom", {
            name: profile.name,
            runCurrent: profile.runCurrent,
            holdPercent: profile.holdPercent,
            steps: profile.steps,
            homingSteps: profile.homingSteps,
            rate: profile.rate
          });
          await post("/api/select", { valve: "custom" });
        } else {
          await post("/api/select", { valve: value });
        }
        await refresh();
      } catch (error) { $("error").textContent = error.message; }
    });

    $("move").addEventListener("click", async () => {
      try {
        const targetPercent = $("target").value;
        await post("/api/target", { percent: targetPercent });
        await post("/api/move");
        targetDirty = false;
        await refresh();
      } catch (error) { $("error").textContent = error.message; }
    });
    $("stop").addEventListener("click", async () => {
      try { await post("/api/stop"); await refresh(); }
      catch (error) { $("error").textContent = error.message; }
    });
    $("home").addEventListener("click", async () => {
      if (!confirm("Homing startet eine Referenzfahrt zum geschlossenen Anschlag. Fortfahren?")) return;
      try { await post("/api/home"); await refresh(); }
      catch (error) { $("error").textContent = error.message; }
    });
    $("reselect").addEventListener("click", async () => {
      if (!confirm("Der Treiber wird deaktiviert und der Regler startet neu. Danach kannst du ein anderes Ventil wählen. Fortfahren?")) return;
      try {
        await post("/api/reselect");
        $("error").textContent = "Regler startet neu ...";
      } catch (error) { $("error").textContent = error.message; }
    });

    renderProfiles();
    refresh();
    setInterval(refresh, 700);
  </script>
</body>
</html>
)HTML";
