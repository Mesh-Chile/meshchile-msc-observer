(() => {
  "use strict";
  const $ = (s) => document.querySelector(s);
  const el = (t, c, h) => { const e = document.createElement(t); if (c) e.className = c; if (h != null) e.innerHTML = h; return e; };
  const ROLES = { repeater: "Repeater", room_server: "Room Server" };

  const supported = "serial" in navigator;
  $("#supported").classList.toggle("hide", !supported);
  $("#unsupported").style.display = supported ? "none" : "block";

  let DATA, state = { version: null, model: null, device: null, role: "repeater" };
  let lastBlob = null;

  // cache: no-cache => revalida siempre (si no, al publicar una version nueva el
  // navegador se queda con el JSON viejo y la pagina no ofrece los firmwares nuevos).
  fetch("firmwares.json", { cache: "no-cache" }).then((r) => r.json()).then((d) => {
    DATA = d;
    renderVersions();
    // deep-link ?v=v1.16.0 para compartir una version puntual
    const want = new URLSearchParams(location.search).get("v");
    const pick = d.versions.find((v) => v.id === want);
    selectVersion(pick ? pick.id : (d.default_version || d.versions[0].id));
    // deep-link ?m=C para abrir un modelo puntual (p.ej. el experimental)
    const wantModel = new URLSearchParams(location.search).get("m");
    if (wantModel && models().some((m) => m.id === wantModel && m.available)) selectModel(wantModel);
  }).catch((e) => {
    $("#action").innerHTML = '<p class="sel">No pude cargar firmwares.json (' + e.message + ").</p>";
  });

  function renderVersions() {
    const sel = $("#ver-sel"); sel.innerHTML = "";
    DATA.versions.forEach((v) => {
      const o = el("option", null, v.label + (v.latest ? " · última" : ""));
      o.value = v.id;
      sel.appendChild(o);
    });
    sel.onchange = () => selectVersion(sel.value);
  }

  function selectVersion(id) {
    state.version = id;
    const v = version();
    $("#ver-sel").value = id;
    const url = new URL(location.href);
    if (v.latest) url.searchParams.delete("v"); else url.searchParams.set("v", v.id);
    history.replaceState(null, "", url);
    const warn = $("#oldver");
    warn.style.display = v.latest ? "none" : "block";
    if (!v.latest) {
      const latest = DATA.versions.find((x) => x.latest);
      warn.innerHTML = "⚠️ Estás en <b>" + v.label + "</b>" + (v.note ? " — " + v.note : "") +
        (latest ? ' Cambia arriba a <b>' + latest.label + "</b> para la última." : "");
    }
    renderModels();
    // mantener el modelo elegido si existe en esta version, si no el primero disponible
    const keep = models().find((m) => m.id === state.model && m.available);
    selectModel((keep || models().find((m) => m.available) || models()[0]).id);
  }

  function version() { return DATA.versions.find((v) => v.id === state.version) || DATA.versions[0]; }
  function models() { return version().models; }

  function renderModels() {
    const seg = $("#model-seg"); seg.innerHTML = "";
    models().forEach((m) => {
      const b = el("button", null, m.name + (m.available ? "" : " ·") +
        (m.experimental ? '<span class="exp-badge">EXPERIMENTAL</span>' : ""));
      b.setAttribute("role", "tab");
      b.onclick = () => selectModel(m.id);
      b.dataset.model = m.id;
      seg.appendChild(b);
    });
  }

  function selectModel(id) {
    state.model = id;
    const m = model();
    document.querySelectorAll("#model-seg button").forEach((b) =>
      b.setAttribute("aria-selected", b.dataset.model === id));
    $("#model-desc").textContent = m.desc;
    $("#exp-banner").hidden = !m.experimental;
    // rol: si el modelo no ofrece el elegido (el experimental es solo repeater), el primero que tenga
    const avail = modelRoles();
    if (!avail.includes(state.role)) state.role = avail[0];
    renderRoles();
    renderDevices();
  }

  function model() { return models().find((m) => m.id === state.model); }
  function modelRoles() {
    const m = model();
    const d = m && m.devices && m.devices[0];
    return d ? Object.keys(ROLES).filter((k) => d.roles[k]) : Object.keys(ROLES);
  }

  function renderDevices() {
    const g = $("#dev-grid"); g.innerHTML = "";
    const m = model();
    if (!m.available || !m.devices.length) {
      g.appendChild(el("p", "sel", m.desc.includes("compilación") ? "🛠️ En compilación — disponible pronto." : "Sin equipos disponibles."));
      state.device = null; renderAction(); return;
    }
    m.devices.forEach((dev, i) => {
      const c = el("button", "dev" + (dev.flashable ? "" : ""));
      c.setAttribute("aria-selected", "false");
      c.dataset.dev = dev.id;
      c.innerHTML = '<div class="nm">' + dev.name + '</div><div class="ch">' + dev.chip + "</div>" +
        '<span class="tag">' + (dev.flashable ? "USB / Web" : ".uf2") + "</span>";
      c.onclick = () => selectDevice(dev.id);
      g.appendChild(c);
    });
    // mantener seleccion si existe en este modelo, si no primer equipo
    const keep = m.devices.find((d) => d.id === state.device);
    selectDevice(keep ? keep.id : m.devices[0].id);
  }

  function selectDevice(id) {
    state.device = id;
    document.querySelectorAll("#dev-grid .dev").forEach((c) =>
      c.setAttribute("aria-selected", c.dataset.dev === id));
    renderAction();
  }

  function renderRoles() {
    const seg = $("#role-seg"); seg.innerHTML = "";
    Object.entries(ROLES).filter(([k]) => modelRoles().includes(k)).forEach(([k, label]) => {
      const b = el("button", null, label);
      b.setAttribute("role", "tab");
      b.setAttribute("aria-selected", state.role === k);
      b.dataset.role = k;
      b.onclick = () => { state.role = k; renderRoles(); renderAction(); };
      seg.appendChild(b);
    });
  }

  function device() { const m = model(); return m.devices.find((d) => d.id === state.device); }

  function renderAction() {
    const a = $("#action"); a.innerHTML = "";
    const m = model(), dev = device();
    if (!dev) { a.innerHTML = '<p class="sel">Elige un modelo con equipos disponibles.</p>'; $("#config-slot").innerHTML = ""; return; }
    const roleLabel = ROLES[state.role];
    const file = dev.roles[state.role].file;

    const v = version();
    a.appendChild(el("p", "sel", "Vas a flashear <b>" + dev.name + "</b> · <b>" + roleLabel +
      "</b> · <b>" + m.name + "</b> · <b>" + v.label + "</b>" +
      (m.commit ? ' <span class="hint">(' + m.commit + ")</span>" : "") +
      (m.experimental ? ' <span class="exp-badge">EXPERIMENTAL</span>' : "")));

    if (dev.flashable) {
      if (!supported) {
        a.appendChild(dlBtn(file, "Descargar .bin (flashea con esptool)"));
        a.appendChild(el("p", "hint", "Web Serial no disponible. Flashea el <code>-merged.bin</code> a <code>0x0</code> con esptool."));
      } else {
        if (lastBlob) { URL.revokeObjectURL(lastBlob); lastBlob = null; }
        const abs = new URL(file, location.href).href;
        const manifest = {
          name: "MeshChile " + dev.name + " " + roleLabel,
          version: v.label + "-meshchile" + (m.experimental ? "-bridge" : "") + (m.commit ? "-" + m.commit : ""),
          new_install_prompt_erase: true,
          builds: [{ chipFamily: dev.chipFamily, parts: [{ path: abs, offset: 0 }] }]
        };
        lastBlob = URL.createObjectURL(new Blob([JSON.stringify(manifest)], { type: "application/json" }));
        const ib = document.createElement("esp-web-install-button");
        ib.manifest = lastBlob;
        const btn = el("button", "btn btn-primary", "⚡ Conectar y flashear");
        btn.slot = "activate";
        ib.appendChild(btn);
        const unsup = el("span", null, "");
        unsup.slot = "unsupported"; ib.appendChild(unsup);
        a.appendChild(ib);
        a.appendChild(dlBtn(file, "o descargar .bin"));
        a.appendChild(el("p", "hint", "Conecta el equipo por USB, presiona <b>Conectar y flashear</b> y elige el puerto. El firmware trae el preset LoRa de Chile horneado."));
      }
    } else {
      // nRF52 (RAK): no Web Serial, se arrastra el .uf2
      a.appendChild(dlBtn(file, "⬇ Descargar .uf2"));
      a.appendChild(el("p", "hint", "El RAK4631 (nRF52) se flashea por <b>arrastre</b>: doble-reset para entrar al bootloader (aparece una unidad USB tipo <code>RAK4631</code>/<code>FTHR840BOOT</code>) y <b>copia el .uf2</b> ahí. Se reinicia solo."));
    }
    renderConfig(m, dev, roleLabel);
  }

  function dlBtn(file, label) {
    const b = el("a", "btn btn-ghost", label);
    b.href = file; b.setAttribute("download", "");
    b.style.marginLeft = "10px";
    return b;
  }

  function renderConfig(m, dev, roleLabel) {
    const slot = $("#config-slot"); slot.innerHTML = "";
    const d = el("details", "cfg");
    d.appendChild(el("summary", null, "Configuración después de flashear"));
    const body = el("div", "body");

    if (m.experimental) {
      d.open = true;
      renderBridgeGuide(body);
    } else if (m.id === "A") {
      body.appendChild(el("p", null,
        "En el <b>host Linux</b> junto al nodo (Raspberry Pi/mini-PC), instala la capa MQTT que lee el nodo por USB y publica al broker nacional:"));
      body.appendChild(cli(
        "# clona el repo del observer MeshChile y corre:\n" +
        "sudo ./repeater/install-mctomqtt.sh\n" +
        "# te pregunta tu IATA (ej: SCL) y el puerto serial (/dev/ttyACM0)"));
      body.appendChild(el("p", "hint",
        "La auth es auto-soberana: meshcoretomqtt lee la llave del nodo por serial y firma el token. No necesitas cuenta."));
    } else {
      body.appendChild(el("p", null,
        "El nodo publica solo por su WiFi. Configúralo por <b>consola serial</b> (terminal serie o la app MeshCore) pegando:"));
      body.appendChild(cli(
        "set name <TU-NODO>\n" +
        "set wifi.ssid <TuWiFi>\n" +
        "set wifi.pwd <TuClave>\n" +
        "<span class=c># radio Chile (ya viene horneada; opcional):</span>\n" +
        "set radio 927.875,62.5,8,5\n" +
        "set mqtt.iata SCL\n" +
        "set mqtt1.preset custom\n" +
        "set mqtt1.server wss://mqtt-msc.meshchile.cl:443/mqtt\n" +
        "set mqtt1.audience mqtt-msc.meshchile.cl\n" +
        "set mqtt.rx on\n" +
        "set mqtt.packets on\n" +
        "set mqtt.status on\n" +
        "set timezone America/Santiago\n" +
        "reboot"));
      body.appendChild(el("p", "hint",
        "El <code>audience</code> activa la firma Ed25519 (usuario <code>v1_&lt;PUBKEY&gt;</code>), justo lo que espera el broker nacional. Publica a <code>meshcore/&lt;IATA&gt;/&lt;PUBKEY&gt;/{packets,status}</code>."));
    }
    d.appendChild(body); slot.appendChild(d);
  }

  // Guía del modelo C (repetidor + observer + puente meshchan). Ver
  // repeater/firmware/meshchan/README.md en el repo.
  function renderBridgeGuide(body) {
    body.appendChild(el("p", null,
      "Todo se configura por <b>consola serial</b> (USB) o, una vez instalado, por <b>RF</b> desde la app MeshCore " +
      "(Administrar el repetidor → línea de comandos). El puente viene <b>apagado</b>."));

    body.appendChild(el("h3", null, "1 · Observer y WiFi (igual que el modelo B)"));
    body.appendChild(cli(
      "set name <TU-NODO>\n" +
      "password <CLAVE-ADMIN-NUEVA>\n" +
      "set wifi.ssid <TuWiFi>\n" +
      "set wifi.pwd <TuClave>\n" +
      "set mqtt.iata <IATA>\n" +
      "set mqtt1.preset custom\n" +
      "set mqtt1.server wss://mqtt-msc.meshchile.cl:443/mqtt\n" +
      "set mqtt1.audience mqtt-msc.meshchile.cl\n" +
      "set mqtt.rx on\n" +
      "set mqtt.packets on\n" +
      "set mqtt.status on\n" +
      "set timezone America/Santiago"));
    body.appendChild(el("p", "hint",
      "Cambia la clave de admin (viene <code>password</code>): con ella cualquiera podría reconfigurar el puente por RF. " +
      "Usa un <b>nombre de nodo corto</b>: va delante de cada mensaje que el puente inyecta y le resta espacio al texto."));

    body.appendChild(el("h3", null, "2 · Credenciales del puente"));
    body.appendChild(el("p", null,
      'Pídele usuario y clave del hub a <a href="https://t.me/n3v1l" target="_blank" rel="noopener">@n3v1l por Telegram</a>. ' +
      "Después, con los datos que te den:"));
    body.appendChild(cli(
      "set meshchan.user <USUARIO>\n" +
      "set meshchan.pass <CLAVE>\n" +
      "set meshchan.iata <IATA>\n" +
      "set meshchan.channels Public,bots,emergencias\n" +
      "set meshchan.enabled on\n" +
      "reboot"));
    body.appendChild(el("p", "hint",
      "El hub ya viene puesto (<code>bridge-msc.meshchile.cl:8884</code>). La primera vez que lo enciendes hace falta el " +
      "<code>reboot</code>; después, cambiar usuario o clave se aplica al tiro. Cambiar canales requiere <code>reboot</code>."));

    body.appendChild(el("h3", null, "3 · Verifica"));
    body.appendChild(cli("get meshchan\nget meshchan.stats"));
    body.appendChild(el("p", "hint",
      "<code>get meshchan</code> debe decir <b>meshchan conectado</b>; <code>get meshchan.stats</code> muestra los mensajes publicados, inyectados y descartados."));
    body.appendChild(el("p", null,
      "Prueba de punta a punta: escribe en el canal <b>Public</b> desde otro nodo de tu zona y revisa que aparezca en " +
      'la pestaña Mensajes de <a href="https://mapa-msc.meshchile.cl/#mensajes" target="_blank" rel="noopener">mapa-msc.meshchile.cl</a> ' +
      "o en otra isla. Y al revés: que lo que escriben en otra isla te llegue por radio como <code>&lt;tu-nodo&gt;: [IATA] nick: texto</code>."));

    body.appendChild(el("h3", null, "Heltec V3 (sin PSRAM)"));
    body.appendChild(el("p", null,
      "Mantiene solo 2 conexiones seguras y el puente usa una: con el puente encendido el observer conecta <b>solo su primer " +
      "slot habilitado</b> (<code>mqtt1</code>). Si tenías dos slots, elige cuál dejar con <code>set mqtt2.preset none</code>. " +
      "La Heltec V4 y la Xiao S3 no tienen esta limitación."));

    body.appendChild(el("h3", null, "Por RF y seguridad"));
    body.appendChild(el("ol", null,
      "<li>Todos los comandos <code>meshchan.*</code> funcionan por RF para un admin del repetidor.</li>" +
      "<li>La clave del hub se puede <b>escribir</b> por RF pero <b>solo se lee por USB</b>: por RF <code>get meshchan.pass</code> responde <code>********</code>.</li>" +
      "<li>Si cambia el WiFi del lugar, el nodo sigue en la malla: mándale el WiFi nuevo por RF sin subir al cerro.</li>" +
      "<li>Para apagarlo: <code>set meshchan.enabled off</code>.</li>"));

    body.appendChild(el("p", "hint",
      'Detalle técnico y todos los comandos: <a href="https://github.com/Mesh-Chile/meshchile-msc-observer/tree/main/repeater/firmware/meshchan" target="_blank" rel="noopener">repeater/firmware/meshchan</a>.'));
  }

  function cli(text) {
    const wrap = el("div"); wrap.style.position = "relative";
    // Se escapa todo (los marcadores tipo <TU-NODO> se perdían como etiquetas HTML)
    // y solo se deja pasar el <span class=c> de los comentarios.
    const safe = text.replace(/&/g, "&amp;").replace(/</g, "&lt;").replace(/>/g, "&gt;")
      .replace(/&lt;span class=c&gt;/g, '<span class="c">').replace(/&lt;\/span&gt;/g, "</span>");
    const pre = el("pre", "cli", safe);
    const btn = el("button", "copy", "copiar");
    btn.onclick = () => {
      const plain = text.replace(/<\/?span[^>]*>/g, "");
      navigator.clipboard.writeText(plain).then(() => { btn.textContent = "✓ copiado"; setTimeout(() => btn.textContent = "copiar", 1500); });
    };
    pre.appendChild(btn); wrap.appendChild(pre);
    return wrap;
  }
})();
