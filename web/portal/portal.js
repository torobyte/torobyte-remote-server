(function () {
  const SESSION_KEY = "torobyte_portal_session_v1";
  const WEB_TARGET_KEY = "torobyte_web_target";

  let session = null;
  let folders = [];
  let technicians = [];
  let selectedFolderId = 0;
  let shareFolderId = 0;
  let searchQuery = "";
  let onlineOnly = false;
  let gridMode = false;
  let srProfile = null;
  let chatPeerId = "";
  let chatPeerName = "";
  let chatPollTimer = null;
  let diagDeviceId = "";
  let diagDeviceName = "";
  let diagPollTimer = null;
  let pendingTotpSecret = "";
  let lastPortalReports = [];

  const $ = (id) => document.getElementById(id);

  function loadStoredSession() {
    try {
      const raw = localStorage.getItem(SESSION_KEY);
      if (!raw) return null;
      const parsed = JSON.parse(raw);
      if (parsed && parsed.token) return parsed;
    } catch (_) {}
    return null;
  }

  function saveStoredSession(s) {
    session = s;
    try {
      if (s) localStorage.setItem(SESSION_KEY, JSON.stringify(s));
      else localStorage.removeItem(SESSION_KEY);
    } catch (_) {}
  }

  function formatId(raw) {
    const d = String(raw || "").replace(/\D/g, "");
    if (d.length === 9) return `${d.slice(0, 3)} ${d.slice(3, 6)} ${d.slice(6, 9)}`;
    return raw || "";
  }

  function translateError(code) {
    const map = {
      invalid_credentials: "Usuario o contraseña incorrectos.",
      account_disabled: "Esta cuenta está deshabilitada.",
      plan_expired: "Tu licencia venció. Contacta al administrador para renovarla.",
      device_limit_reached: "Alcanzaste el límite de equipos de tu plan actual.",
      duplicate_device_id: "Ya existe un equipo registrado con ese mismo ID en tu cuenta.",
      slug_taken: "Ese identificador de enlace ya está en uso por otro técnico.",
      invalid_slug: "El identificador debe tener entre 3 y 48 caracteres (letras, números o guiones).",
      too_many_attempts: "Demasiados intentos fallidos. Espera unos minutos.",
      unauthorized: "Tu sesión expiró. Vuelve a iniciar sesión.",
      forbidden: "No tienes permisos para modificar esta empresa.",
      user_not_found: "No se encontró un técnico activo con ese usuario.",
      cannot_share_with_self: "No puedes compartir una carpeta contigo mismo.",
      invalid_folder_name: "Ingresa un nombre válido para la empresa.",
      invalid_device_name: "Ingresa un nombre válido para el equipo.",
      invalid_device_id: "El ID del equipo debe tener 9 dígitos.",
      invalid_device_password: "La contraseña del equipo puede tener hasta 32 caracteres.",
      invalid_current_password: "La contraseña actual es incorrecta.",
      invalid_new_password: "La nueva contraseña debe tener entre 6 y 64 caracteres.",
      "2fa_required": "Ingresa el código de 6 dígitos de tu app Authenticator.",
      invalid_2fa_code: "Código 2FA incorrecto o vencido. Intenta con el código actual.",
      viewer_readonly: "Tu rol es Solo visualización y no permite realizar cambios ni ejecutar comandos.",
    };
    return map[code] || `No se pudo completar la operación (${code || "error"}).`;
  }

  function showPortalAlert(msg) {
    const el = $("portal-alert");
    if (!msg) {
      el.classList.add("hidden");
      el.textContent = "";
    } else {
      el.textContent = msg;
      el.classList.remove("hidden");
    }
  }

  async function api(path, options = {}) {
    const headers = Object.assign({ "Content-Type": "application/json" }, options.headers || {});
    if (session && session.token) {
      headers["Authorization"] = `Bearer ${session.token}`;
    }
    const res = await fetch(path, {
      ...options,
      headers,
      cache: "no-store",
    });
    const data = await res.json().catch(() => ({}));
    if (res.status === 401 && path !== "/api/account/login") {
      saveStoredSession(null);
      showLogin("Tu sesión expiró. Vuelve a iniciar sesión.");
      throw new Error("unauthorized");
    }
    if (!res.ok) {
      const err = new Error(data.error || `http_${res.status}`);
      err.data = data;
      throw err;
    }
    return data;
  }

  function setTechAuthCookie(active) {
    const secure = window.location.protocol === "https:" ? "; Secure" : "";
    if (active) {
      document.cookie = "torobyte_tech_auth=1; path=/; SameSite=Lax" + secure;
    } else {
      document.cookie = "torobyte_tech_auth=; path=/; max-age=0; SameSite=Lax" + secure;
    }
  }

  function showLogin(errorMsg = "") {
    setTechAuthCookie(false);
    $("portal-view").classList.add("hidden");
    $("login-view").classList.remove("hidden");
    const err = $("login-error");
    if (errorMsg) {
      err.textContent = errorMsg;
      err.classList.remove("hidden");
    } else {
      err.classList.add("hidden");
    }
  }

  function showPortal() {
    setTechAuthCookie(true);
    $("login-view").classList.add("hidden");
    $("portal-view").classList.remove("hidden");
    const u = session.user || {};
    $("user-label").textContent = `${u.display_name || u.username} (@${u.username})`;
    const roleMap = { super_admin: "Super Admin", company_admin: "Admin Empresa", technician: "Técnico", viewer: "Solo ver" };
    if ($("role-pill")) {
      $("role-pill").textContent = roleMap[u.role || "technician"] || "Técnico";
      $("role-pill").classList.remove("hidden");
    }
    if ($("btn-2fa")) {
      $("btn-2fa").textContent = u.totp_enabled ? "🔒 2FA ✓" : "🔓 2FA";
    }
  }

  function openWebConnection(deviceId, password, name, opts = {}) {
    const cleanId = String(deviceId || "").replace(/\D/g, "");
    if (cleanId.length !== 9) {
      showPortalAlert("El ID del equipo debe tener 9 dígitos.");
      return;
    }
    const isViewerRole = (session?.user?.role === "viewer");
    const viewOnly = isViewerRole || Boolean(opts.viewOnly);
    const folderName = opts.folderName || "";
    setTechAuthCookie(true);
    const secure = window.location.protocol === "https:" ? "; Secure" : "";
    document.cookie = "torobyte_web_launch=1; path=/; max-age=20; SameSite=Lax" + secure;
    try {
      localStorage.setItem(
        WEB_TARGET_KEY,
        JSON.stringify({
          id: cleanId,
          password: password || "",
          name: name || formatId(cleanId),
          viewOnly,
          directPopup: true,
          expiresAt: Date.now() + 45000,
        })
      );
    } catch (_) {}
    const w = Math.min(1400, Math.max(1024, Math.round(window.screen.availWidth * 0.88)));
    const h = Math.min(900, Math.max(680, Math.round(window.screen.availHeight * 0.88)));
    const left = Math.max(0, Math.round((window.screen.availWidth - w) / 2));
    const top = Math.max(0, Math.round((window.screen.availHeight - h) / 2));
    const features = `popup=yes,width=${w},height=${h},left=${left},top=${top},menubar=no,toolbar=no,location=no,status=no,resizable=yes,scrollbars=no`;
    const pop = window.open(`/web/?popup=1${viewOnly ? "&view_only=1" : ""}&t=${Date.now()}`, `tb_remote_${cleanId}`, features);
    if (pop) pop.focus();
    // Register auditable session report
    const startedMs = Date.now();
    api("/api/account/sessions/start", {
      method: "POST",
      body: JSON.stringify({
        device_id: cleanId,
        device_name: name || formatId(cleanId),
        folder_name: folderName,
        source: "web",
        view_only: viewOnly,
      }),
    }).then((res) => {
      const uid = res?.session?.session_uid;
      if (!uid || !pop) return;
      const watcher = setInterval(() => {
        if (pop.closed) {
          clearInterval(watcher);
          const dur = Math.max(1, Math.round((Date.now() - startedMs) / 1000));
          api("/api/account/sessions/end", {
            method: "POST",
            body: JSON.stringify({ session_uid: uid, duration_seconds: dur, notes: "" }),
          }).catch(() => {});
        }
      }, 2500);
    }).catch(() => {});
  }

  function render() {
    let totalDevices = 0;
    let totalOnline = 0;
    let totalFavorites = 0;
    const owned = [];
    const shared = [];
    const editableFolders = [];
    let selectedFolder = null;

    for (const f of folders) {
      const devs = f.devices || [];
      const onlineCount = devs.filter((d) => d.online).length;
      const favCount = devs.filter((d) => d.is_favorite).length;
      totalDevices += devs.length;
      totalOnline += onlineCount;
      totalFavorites += favCount;
      f._online = onlineCount;
      if (f.owned) owned.push(f);
      else shared.push(f);
      if (f.owned || f.permission === "edit") editableFolders.push(f);
      if (f.id === selectedFolderId) selectedFolder = f;
    }

    if (selectedFolderId > 0 && !selectedFolder) {
      selectedFolderId = 0;
    }

    $("all-count").textContent = `${totalOnline}/${totalDevices}`;
    $("folder-all").classList.toggle("active", selectedFolderId === 0);
    if ($("fav-count")) $("fav-count").textContent = String(totalFavorites);
    if ($("folder-favorites")) $("folder-favorites").classList.toggle("active", selectedFolderId === -1);
    if ($("kpi-p-online")) $("kpi-p-online").textContent = String(totalOnline);
    if ($("kpi-p-total")) $("kpi-p-total").textContent = String(totalDevices);
    if ($("kpi-p-fav")) $("kpi-p-fav").textContent = String(totalFavorites);
    if (session && session.user && $("plan-pill")) {
      const u = session.user;
      const plan = u.plan_name || "Pro";
      const quota = u.max_devices > 0 ? ` · ${totalDevices}/${u.max_devices}` : "";
      const isLifetime = plan.toLowerCase() === "de por vida";
      $("plan-pill").textContent = `${isLifetime ? "★ " : ""}Plan ${plan}${quota}`;
      $("plan-pill").classList.remove("hidden");
    }

    const ownedWrap = $("owned-folders");
    ownedWrap.replaceChildren();
    if (!owned.length) {
      const p = document.createElement("p");
      p.style.cssText = "font-size:12px;color:#94a3b8;padding:4px 6px;";
      p.textContent = "Crea una empresa con «+ Nueva».";
      ownedWrap.append(p);
    }
    for (const f of owned) {
      const isSr = f.name === "Soporte Rápido";
      const btn = document.createElement("button");
      btn.type = "button";
      btn.className = "folder-item" + (isSr ? " sr-folder" : "") + (selectedFolderId === f.id ? " active" : "");
      const shareCount = (f.shares || []).length;
      btn.innerHTML = `
        <div style="min-width:0;">
          <span class="fname"></span>
          ${shareCount ? `<span class="fsub">Compartida (${shareCount})</span>` : ""}
        </div>
        <span class="fcount ${f._online > 0 ? "online" : ""}">${f._online}/${(f.devices || []).length}</span>
      `;
      btn.querySelector(".fname").textContent = isSr ? `⚡ ${f.name}` : f.name;
      btn.addEventListener("click", () => {
        selectedFolderId = f.id;
        render();
      });
      ownedWrap.append(btn);
    }

    const sharedSec = $("shared-section");
    const sharedWrap = $("shared-folders");
    sharedWrap.replaceChildren();
    sharedSec.classList.toggle("hidden", shared.length === 0);
    for (const f of shared) {
      const btn = document.createElement("button");
      btn.type = "button";
      btn.className = "folder-item" + (selectedFolderId === f.id ? " active" : "");
      btn.innerHTML = `
        <div style="min-width:0;">
          <span class="fname"></span>
          <span class="fsub"></span>
        </div>
        <span class="fcount ${f._online > 0 ? "online" : ""}">${f._online}/${(f.devices || []).length}</span>
      `;
      btn.querySelector(".fname").textContent = f.name;
      btn.querySelector(".fsub").textContent = `de ${f.owner_username} · ${f.permission === "edit" ? "Editar" : "Ver"}`;
      btn.addEventListener("click", () => {
        selectedFolderId = f.id;
        render();
      });
      sharedWrap.append(btn);
    }

    if (selectedFolderId === -1) {
      $("selected-title").textContent = "★ Favoritos";
      $("selected-subtitle").textContent = `${totalFavorites} ${totalFavorites === 1 ? "equipo favorito" : "equipos favoritos"}`;
      $("btn-share-folder").classList.add("hidden");
      $("btn-rename-folder").classList.add("hidden");
      $("btn-delete-folder").classList.add("hidden");
      $("btn-add-device").classList.toggle("hidden", editableFolders.length === 0);
    } else if (!selectedFolder) {
      $("selected-title").textContent = "Todos los equipos";
      $("selected-subtitle").textContent = `${owned.length} propias · ${shared.length} compartidas contigo`;
      $("btn-share-folder").classList.add("hidden");
      $("btn-rename-folder").classList.add("hidden");
      $("btn-delete-folder").classList.add("hidden");
      $("btn-add-device").classList.toggle("hidden", editableFolders.length === 0);
    } else {
      $("selected-title").textContent = selectedFolder.name;
      if (selectedFolder.owned) {
        const sc = (selectedFolder.shares || []).length;
        $("selected-subtitle").textContent = sc
          ? `Empresa propia · Compartida con ${sc} ${sc === 1 ? "técnico" : "técnicos"}`
          : "Empresa propia";
      } else {
        $("selected-subtitle").textContent = `Compartida por ${selectedFolder.owner_display_name || selectedFolder.owner_username} · Permiso: ${selectedFolder.permission === "edit" ? "Editar" : "Solo ver y conectar"}`;
      }
      $("btn-share-folder").classList.toggle("hidden", !selectedFolder.owned);
      $("btn-rename-folder").classList.toggle("hidden", !selectedFolder.owned);
      $("btn-delete-folder").classList.toggle("hidden", !selectedFolder.owned);
      $("btn-add-device").classList.toggle("hidden", !(selectedFolder.owned || selectedFolder.permission === "edit"));
    }

    // Populate folder selector in Add/Edit Device modal
    const devFolderSel = $("dev-folder");
    const prevSelVal = devFolderSel.value;
    devFolderSel.replaceChildren();
    for (const f of editableFolders) {
      const opt = document.createElement("option");
      opt.value = String(f.id);
      opt.textContent = f.owned ? f.name : `${f.name} (de ${f.owner_username})`;
      devFolderSel.append(opt);
    }
    if (prevSelVal) devFolderSel.value = prevSelVal;

    // Render devices
    const q = searchQuery.trim().toLowerCase();
    const list = $("device-list");
    list.replaceChildren();
    const visibleDevices = [];
    for (const f of folders) {
      if (selectedFolderId > 0 && f.id !== selectedFolderId) continue;
      const canEdit = f.owned || f.permission === "edit";
      for (const d of f.devices || []) {
        if (selectedFolderId === -1 && !d.is_favorite) continue;
        if (q) {
          const hay = `${d.name} ${d.device_id} ${f.name} ${d.notes || ""}`.toLowerCase();
          if (!hay.includes(q)) continue;
        }
        if (onlineOnly && !d.online) continue;
        visibleDevices.push({ ...d, folder_name: f.name, canEdit });
      }
    }
    visibleDevices.sort((a, b) => (b.is_favorite ? 1 : 0) - (a.is_favorite ? 1 : 0));
    list.classList.toggle("grid-view", gridMode);

    if (!visibleDevices.length) {
      const empty = document.createElement("div");
      empty.className = "empty-state";
      empty.textContent = editableFolders.length
        ? "No hay equipos en esta vista. Usa «+ Agregar equipo» para guardar un equipo."
        : "Crea tu primera empresa o carpeta en el panel izquierdo para comenzar.";
      list.append(empty);
      return;
    }

    for (const d of visibleDevices) {
      const card = document.createElement("div");
      card.className = "device-card";

      const left = document.createElement("div");
      left.className = "dev-left";
      const tel = d.telemetry || null;
      let telHtml = "";
      if (tel) {
        const ramPct = tel.ram_total_mb > 0 ? Math.round((tel.ram_used_mb / tel.ram_total_mb) * 100) : 0;
        const diskPct = tel.disk_total_gb > 0 ? Math.round((tel.disk_used_gb / tel.disk_total_gb) * 100) : 0;
        telHtml = `<div class="dev-telemetry">
          ${tel.os_name ? `<span class="tel-pill">${tel.os_name}</span>` : ""}
          ${tel.app_version ? `<span class="tel-pill">v${tel.app_version}</span>` : ""}
          <span class="tel-pill">CPU ${Math.round(tel.cpu_percent || 0)}%</span>
          ${tel.ram_total_mb > 0 ? `<span class="tel-pill">RAM ${ramPct}%</span>` : ""}
          ${tel.disk_total_gb > 0 ? `<span class="tel-pill">Disco ${diskPct}%</span>` : ""}
        </div>`;
      }
      left.innerHTML = `
        <button type="button" class="fav-star-btn" title="${d.is_favorite ? "Quitar de favoritos" : "Agregar a favoritos"}" style="background:none;border:none;cursor:pointer;font-size:18px;line-height:1;padding:2px 4px;color:${d.is_favorite ? "#f59e0b" : "#94a3b8"};">${d.is_favorite ? "★" : "☆"}</button>
        <span class="status-dot ${d.online ? "online" : ""}"></span>
        <div class="dev-info">
          <div class="dev-title">
            <strong class="d-name"></strong>
            ${selectedFolderId <= 0 ? `<span class="tag d-folder"></span>` : ""}
            ${d.is_critical ? `<span class="tag crit-tag" title="Alerta tras ${d.alert_offline_minutes || 5} min desconectado">🔔 Crítico (${d.alert_offline_minutes || 5}m)</span>` : ""}
          </div>
          <div class="dev-meta">
            <span>ID: ${formatId(d.device_id)}</span>
            <span class="${d.online ? "is-online" : ""}">${d.online ? "● En línea" : "○ Desconectado"}</span>
            ${d.has_password ? `<span class="has-pw">Clave guardada</span>` : ""}
          </div>
          ${telHtml}
          ${d.notes ? `<div class="dev-notes"></div>` : ""}
        </div>
      `;
      left.querySelector(".d-name").textContent = d.name;
      if (selectedFolderId <= 0) left.querySelector(".d-folder").textContent = d.folder_name;
      if (d.notes) left.querySelector(".dev-notes").textContent = d.notes;
      left.querySelector(".fav-star-btn").addEventListener("click", async () => {
        const nextFav = !d.is_favorite;
        for (const ff of folders) {
          for (const dd of ff.devices || []) {
            if (dd.id === d.id) dd.is_favorite = nextFav;
          }
        }
        render();
        try {
          await api(`/api/account/devices/${d.id}/favorite`, {
            method: "POST",
            body: JSON.stringify({ is_favorite: nextFav }),
          });
        } catch (_) {}
      });

      const actions = document.createElement("div");
      actions.className = "dev-actions";

      const isViewer = session?.user?.role === "viewer";
      const connBtn = document.createElement("button");
      connBtn.type = "button";
      connBtn.className = "btn primary sm";
      connBtn.textContent = isViewer ? "👁 Solo ver" : "Conectar";
      connBtn.addEventListener("click", () =>
        openWebConnection(d.device_id, d.password, d.name, { viewOnly: isViewer, folderName: d.folder_name })
      );
      actions.append(connBtn);

      if (!isViewer) {
        const viewBtn = document.createElement("button");
        viewBtn.type = "button";
        viewBtn.className = "btn sm";
        viewBtn.textContent = "👁";
        viewBtn.title = "Conectar en modo Solo ver (sin mouse ni teclado)";
        viewBtn.addEventListener("click", () =>
          openWebConnection(d.device_id, d.password, d.name, { viewOnly: true, folderName: d.folder_name })
        );
        actions.append(viewBtn);
      }

      const diagBtn = document.createElement("button");
      diagBtn.type = "button";
      diagBtn.className = "btn sm";
      diagBtn.textContent = "🩺";
      diagBtn.title = "Diagnóstico rápido, telemetría y acciones remotas";
      diagBtn.addEventListener("click", () => openDiagnosticsModal(d.device_id, d.name));
      actions.append(diagBtn);

      const chatBtn = document.createElement("button");
      chatBtn.type = "button";
      chatBtn.className = "btn sm";
      chatBtn.textContent = "Chat";
      chatBtn.title = "Chat previo con historial de 15 días";
      chatBtn.addEventListener("click", () => openPreChatModal(d.device_id, d.name));
      actions.append(chatBtn);

      if (d.canEdit && !isViewer) {
        const critBtn = document.createElement("button");
        critBtn.type = "button";
        critBtn.className = "btn sm";
        critBtn.textContent = d.is_critical ? "🔔" : "🔕";
        critBtn.title = d.is_critical ? "Quitar monitoreo crítico / editar umbral" : "Marcar como equipo crítico con alerta por desconexión";
        critBtn.addEventListener("click", async () => {
          const nextCrit = !d.is_critical;
          let mins = d.alert_offline_minutes || 5;
          if (nextCrit) {
            const ans = window.prompt("¿Tras cuántos minutos desconectado debe dispararse la alerta?", String(mins));
            if (ans === null) return;
            mins = Math.max(1, parseInt(ans, 10) || 5);
          }
          try {
            await api(`/api/account/devices/${d.id}/critical`, {
              method: "POST",
              body: JSON.stringify({ is_critical: nextCrit, alert_offline_minutes: mins }),
            });
            await refresh();
          } catch (e) {
            showPortalAlert(translateError(e.message));
          }
        });
        actions.append(critBtn);
      }

      if (d.canEdit && !isViewer) {
        const editBtn = document.createElement("button");
        editBtn.type = "button";
        editBtn.className = "btn sm";
        editBtn.textContent = "Editar";
        editBtn.addEventListener("click", () => openEditDeviceModal(d));

        const delBtn = document.createElement("button");
        delBtn.type = "button";
        delBtn.className = "btn danger sm";
        delBtn.textContent = "Eliminar";
        delBtn.addEventListener("click", async () => {
          if (!window.confirm(`¿Eliminar el equipo «${d.name}»?`)) return;
          try {
            await api(`/api/account/devices/${d.id}/delete`, { method: "POST", body: "{}" });
            await refresh();
          } catch (e) {
            showPortalAlert(translateError(e.message));
          }
        });
        actions.append(editBtn, delBtn);
      }

      card.append(left, actions);
      list.append(card);
    }

    if (shareFolderId > 0 && !$("modal-share").classList.contains("hidden")) {
      renderShareModal();
    }
  }

  function renderShareModal() {
    const folder = folders.find((f) => f.id === shareFolderId);
    if (!folder) {
      $("modal-share").classList.add("hidden");
      return;
    }
    $("modal-share-title").textContent = `Compartir empresa: ${folder.name}`;

    const chips = $("share-tech-chips");
    chips.replaceChildren();
    for (const t of technicians) {
      const chip = document.createElement("button");
      chip.type = "button";
      chip.className = "tech-chip";
      chip.textContent = `${t.display_name || t.username} (@${t.username})`;
      chip.addEventListener("click", () => {
        $("share-username").value = t.username;
      });
      chips.append(chip);
    }

    const list = $("share-list");
    list.replaceChildren();
    const shares = folder.shares || [];
    if (!shares.length) {
      const p = document.createElement("p");
      p.style.cssText = "font-size:12px;color:#94a3b8;";
      p.textContent = "Esta empresa aún no está compartida con otros técnicos.";
      list.append(p);
      return;
    }
    for (const sh of shares) {
      const row = document.createElement("div");
      row.className = "share-row";
      const info = document.createElement("div");
      info.innerHTML = `<strong></strong><div style="font-size:11px;color:#64748b;">${sh.permission === "edit" ? "Puede ver, conectar y editar" : "Puede ver y conectar"}</div>`;
      info.querySelector("strong").textContent = `${sh.display_name || sh.username} (@${sh.username})`;
      const rm = document.createElement("button");
      rm.type = "button";
      rm.className = "btn danger sm";
      rm.textContent = "Quitar";
      rm.addEventListener("click", async () => {
        try {
          await api(`/api/account/folders/${folder.id}/shares/${sh.user_id}/delete`, { method: "POST", body: "{}" });
          await refresh();
        } catch (e) {
          showPortalAlert(translateError(e.message));
        }
      });
      row.append(info, rm);
      list.append(row);
    }
  }

  function openEditDeviceModal(d) {
    $("modal-device-title").textContent = "Editar equipo";
    $("dev-id").value = String(d.id);
    $("dev-had-pw").value = d.has_password ? "1" : "0";
    $("dev-folder").value = String(d.folder_id);
    $("dev-name").value = d.name;
    $("dev-device-id").value = formatId(d.device_id);
    $("dev-password").value = "";
    $("dev-pw-label").textContent = d.has_password
      ? "Contraseña de acceso (dejar vacío para mantener la guardada)"
      : "Contraseña de acceso (opcional, 6–32 caracteres)";
    $("dev-notes").value = d.notes || "";
    $("modal-device").classList.remove("hidden");
  }

  async function refresh() {
    if (!session) return;
    $("btn-refresh").disabled = true;
    showPortalAlert("");
    try {
      const [ab, users] = await Promise.all([
        api("/api/account/addressbook"),
        api("/api/account/users").catch(() => ({ users: [] })),
      ]);
      if (ab.user) {
        session.user = ab.user;
        saveStoredSession(session);
        showPortal();
      }
      folders = ab.folders || [];
      technicians = users.users || [];
      render();
    } catch (e) {
      if (e.message !== "unauthorized") showPortalAlert(translateError(e.message));
    } finally {
      $("btn-refresh").disabled = false;
    }
  }

  // Event bindings
  $("login-form").addEventListener("submit", async (e) => {
    e.preventDefault();
    $("login-submit").disabled = true;
    $("login-error").classList.add("hidden");
    try {
      const payload = {
        username: $("login-username").value.trim(),
        password: $("login-password").value,
      };
      const totpVal = ($("login-totp")?.value || "").trim();
      if (totpVal) payload.totp_code = totpVal;
      const data = await api("/api/account/login", {
        method: "POST",
        body: JSON.stringify(payload),
      });
      $("login-password").value = "";
      if ($("login-totp")) $("login-totp").value = "";
      if ($("login-totp-wrap")) $("login-totp-wrap").classList.add("hidden");
      saveStoredSession({ token: data.token, user: data.user });
      showPortal();
      await refresh();
    } catch (err) {
      if (err.data?.requires_2fa || err.message === "2fa_required" || err.message === "invalid_2fa_code") {
        $("login-totp-wrap")?.classList.remove("hidden");
        $("login-totp")?.focus();
      }
      $("login-error").textContent = translateError(err.message);
      $("login-error").classList.remove("hidden");
    } finally {
      $("login-submit").disabled = false;
    }
  });

  $("btn-logout").addEventListener("click", async () => {
    if (session) {
      api("/api/account/logout", { method: "POST", body: "{}" }).catch(() => {});
    }
    saveStoredSession(null);
    folders = [];
    selectedFolderId = 0;
    showLogin("");
  });

  $("btn-refresh").addEventListener("click", refresh);
  $("folder-all").addEventListener("click", () => {
    selectedFolderId = 0;
    render();
  });
  if ($("folder-favorites")) {
    $("folder-favorites").addEventListener("click", () => {
      selectedFolderId = -1;
      render();
    });
  }
  $("search-input").addEventListener("input", (e) => {
    searchQuery = e.target.value;
    render();
  });

  $("quick-connect-form").addEventListener("submit", (e) => {
    e.preventDefault();
    openWebConnection($("qc-id").value, $("qc-pw").value, formatId($("qc-id").value));
  });

  $("btn-new-folder").addEventListener("click", () => {
    $("modal-folder-title").textContent = "Nueva empresa / carpeta";
    $("folder-id").value = "0";
    $("folder-name").value = "";
    $("modal-folder").classList.remove("hidden");
    $("folder-name").focus();
  });

  $("btn-rename-folder").addEventListener("click", () => {
    const f = folders.find((x) => x.id === selectedFolderId);
    if (!f) return;
    $("modal-folder-title").textContent = "Renombrar empresa / carpeta";
    $("folder-id").value = String(f.id);
    $("folder-name").value = f.name;
    $("modal-folder").classList.remove("hidden");
    $("folder-name").focus();
  });

  $("btn-delete-folder").addEventListener("click", async () => {
    const f = folders.find((x) => x.id === selectedFolderId);
    if (!f) return;
    if (!window.confirm(`¿Eliminar la empresa «${f.name}» junto con todos sus equipos?`)) return;
    try {
      await api(`/api/account/folders/${f.id}/delete`, { method: "POST", body: "{}" });
      selectedFolderId = 0;
      await refresh();
    } catch (e) {
      showPortalAlert(translateError(e.message));
    }
  });

  $("form-folder").addEventListener("submit", async (e) => {
    e.preventDefault();
    const id = Number($("folder-id").value) || 0;
    const name = $("folder-name").value.trim();
    try {
      if (id === 0) {
        const res = await api("/api/account/folders", { method: "POST", body: JSON.stringify({ name }) });
        if (res.id) selectedFolderId = res.id;
      } else {
        await api(`/api/account/folders/${id}/rename`, { method: "POST", body: JSON.stringify({ name }) });
      }
      $("modal-folder").classList.add("hidden");
      await refresh();
    } catch (err) {
      showPortalAlert(translateError(err.message));
    }
  });

  $("btn-add-device").addEventListener("click", () => {
    $("modal-device-title").textContent = "Agregar equipo";
    $("dev-id").value = "0";
    $("dev-had-pw").value = "0";
    if (selectedFolderId > 0) $("dev-folder").value = String(selectedFolderId);
    $("dev-name").value = "";
    $("dev-device-id").value = "";
    $("dev-password").value = "";
    $("dev-pw-label").textContent = "Contraseña de acceso (opcional, 6–32 caracteres)";
    $("dev-notes").value = "";
    $("modal-device").classList.remove("hidden");
    $("dev-name").focus();
  });

  $("form-device").addEventListener("submit", async (e) => {
    e.preventDefault();
    const rowId = Number($("dev-id").value) || 0;
    const folderId = Number($("dev-folder").value);
    const pw = $("dev-password").value;
    const hadPw = $("dev-had-pw").value === "1";
    const payload = {
      folder_id: folderId,
      name: $("dev-name").value.trim(),
      device_id: $("dev-device-id").value.trim(),
      password: pw,
      keep_password: rowId > 0 && pw === "" && hadPw,
      notes: $("dev-notes").value.trim(),
    };
    const normId = payload.device_id.replace(/\D/g, "");
    if (normId.length === 9) {
      for (const f of folders || []) {
        for (const d of f.devices || []) {
          if (d.id !== rowId && String(d.device_id || "").replace(/\D/g, "") === normId) {
            showPortalAlert(`Ya existe un equipo con el ID ${formatId(normId)} («${d.name}» en ${f.name}). No se permiten duplicados.`);
            return;
          }
        }
      }
    }
    try {
      if (rowId === 0) {
        await api("/api/account/devices", { method: "POST", body: JSON.stringify(payload) });
      } else {
        await api(`/api/account/devices/${rowId}/update`, { method: "POST", body: JSON.stringify(payload) });
      }
      $("modal-device").classList.add("hidden");
      await refresh();
    } catch (err) {
      showPortalAlert(translateError(err.message));
    }
  });

  $("btn-share-folder").addEventListener("click", () => {
    shareFolderId = selectedFolderId;
    $("share-username").value = "";
    $("share-perm").value = "view";
    renderShareModal();
    $("modal-share").classList.remove("hidden");
  });

  $("form-share").addEventListener("submit", async (e) => {
    e.preventDefault();
    try {
      await api(`/api/account/folders/${shareFolderId}/shares`, {
        method: "POST",
        body: JSON.stringify({
          username: $("share-username").value.trim(),
          permission: $("share-perm").value,
        }),
      });
      $("share-username").value = "";
      await refresh();
    } catch (err) {
      showPortalAlert(translateError(err.message));
    }
  });

  $("btn-change-pw").addEventListener("click", () => {
    $("form-password").reset();
    $("pw-alert").classList.add("hidden");
    $("modal-password").classList.remove("hidden");
  });

  $("form-password").addEventListener("submit", async (e) => {
    e.preventDefault();
    const alertEl = $("pw-alert");
    alertEl.className = "alert hidden";
    const cur = $("pw-current").value;
    const nw = $("pw-new").value;
    const cf = $("pw-confirm").value;
    if (nw !== cf) {
      alertEl.textContent = "Las contraseñas nuevas no coinciden.";
      alertEl.className = "alert error";
      return;
    }
    try {
      await api("/api/account/change-password", {
        method: "POST",
        body: JSON.stringify({ current_password: cur, new_password: nw }),
      });
      $("form-password").reset();
      alertEl.textContent = "Contraseña actualizada correctamente.";
      alertEl.className = "alert ok";
    } catch (err) {
      alertEl.textContent = translateError(err.message);
      alertEl.className = "alert error";
    }
  });

  document.querySelectorAll("[data-close]").forEach((btn) => {
    btn.addEventListener("click", () => {
      $(btn.dataset.close).classList.add("hidden");
      if (btn.dataset.close === "modal-chat" && chatPollTimer) {
        clearInterval(chatPollTimer);
        chatPollTimer = null;
      }
    });
  });

  // View toggle + online filter pills
  $("pill-all")?.addEventListener("click", () => {
    onlineOnly = false;
    $("pill-all").classList.add("active");
    $("pill-online").classList.remove("active");
    render();
  });
  $("pill-online")?.addEventListener("click", () => {
    onlineOnly = true;
    $("pill-online").classList.add("active");
    $("pill-all").classList.remove("active");
    render();
  });
  $("view-list")?.addEventListener("click", () => {
    gridMode = false;
    $("view-list").classList.add("active");
    $("view-grid").classList.remove("active");
    render();
  });
  $("view-grid")?.addEventListener("click", () => {
    gridMode = true;
    $("view-grid").classList.add("active");
    $("view-list").classList.remove("active");
    render();
  });

  // White-label branding application
  async function applyWhiteLabelBranding() {
    try {
      const res = await fetch("/api/account/branding", { cache: "no-store" });
      if (!res.ok) return;
      const b = await res.json();
      if (b.primary_color) document.documentElement.style.setProperty("--primary", b.primary_color);
      if (b.accent_color) document.documentElement.style.setProperty("--brand-navy-2", b.accent_color);
      if (b.brand_name) {
        document.title = `Portal Técnico — ${b.brand_name}`;
        const h1 = document.querySelector("#login-view h1");
        if (h1) h1.textContent = `Portal Técnico · ${b.brand_name}`;
      }
      if (b.logo_url) {
        const l1 = $("portal-brand-logo");
        if (l1) l1.src = b.logo_url;
        const l2 = document.querySelector("#login-view img");
        if (l2) l2.src = b.logo_url;
      }
    } catch (_) {}
  }

  // Soporte Rápido customizer modal
  function updateSrPreviewUrl() {
    const slug = ($("sr-slug").value || "").trim().toLowerCase().replace(/[^a-z0-9-]+/g, "-").replace(/^-|-$/g, "");
    const url = `${window.location.origin}/sr/${slug || "soporte"}`;
    $("sr-public-url").value = url;
    $("sr-open-url").href = url;
    if ($("kpi-p-sr") && slug) $("kpi-p-sr").textContent = `/sr/${slug}`;
  }

  async function loadSoporteRapidoProfile() {
    if (!session) return;
    try {
      const res = await api("/api/account/soporte-rapido");
      srProfile = res.profile || null;
      if (srProfile && $("kpi-p-sr")) {
        $("kpi-p-sr").textContent = srProfile.enabled ? `/sr/${srProfile.slug}` : "Pausado";
      }
    } catch (_) {}
  }

  async function openSrModal() {
    $("sr-alert").className = "alert hidden";
    if (!srProfile) await loadSoporteRapidoProfile();
    if (srProfile) {
      $("sr-slug").value = srProfile.slug || "";
      $("sr-title").value = srProfile.title || "";
      $("sr-welcome").value = srProfile.welcome_message || "";
      $("sr-color").value = srProfile.accent_color || "#0284c7";
      $("sr-enabled").value = srProfile.enabled ? "1" : "0";
      $("sr-logo").value = srProfile.logo_url || "";
    }
    updateSrPreviewUrl();
    $("modal-sr").classList.remove("hidden");
  }

  $("btn-soporte-rapido")?.addEventListener("click", openSrModal);
  $("kpi-sr-card")?.addEventListener("click", openSrModal);
  $("sr-slug")?.addEventListener("input", updateSrPreviewUrl);
  $("sr-copy-url")?.addEventListener("click", async () => {
    try {
      await navigator.clipboard.writeText($("sr-public-url").value);
      $("sr-copy-url").textContent = "Copiado ✓";
      setTimeout(() => ($("sr-copy-url").textContent = "Copiar enlace"), 1800);
    } catch (_) {}
  });
  $("form-sr")?.addEventListener("submit", async (e) => {
    e.preventDefault();
    const alertEl = $("sr-alert");
    alertEl.className = "alert hidden";
    try {
      const res = await api("/api/account/soporte-rapido", {
        method: "POST",
        body: JSON.stringify({
          slug: $("sr-slug").value.trim(),
          title: $("sr-title").value.trim(),
          welcome_message: $("sr-welcome").value.trim(),
          accent_color: $("sr-color").value,
          enabled: $("sr-enabled").value === "1",
          logo_url: $("sr-logo").value.trim(),
        }),
      });
      srProfile = res.profile;
      updateSrPreviewUrl();
      alertEl.textContent = "Enlace de Soporte Rápido guardado correctamente.";
      alertEl.className = "alert ok";
    } catch (err) {
      alertEl.textContent = translateError(err.message);
      alertEl.className = "alert error";
    }
  });

  // Pre-connection 15-day chat from Portal Técnico
  function portalTechChatId() {
    const uid = Number(session?.user?.id || 1);
    return String(900000000 + (uid % 99999999));
  }

  async function refreshPreChat() {
    if (!chatPeerId) return;
    try {
      const myId = portalTechChatId();
      const data = await api("/api/account/chat/poll", {
        method: "POST",
        body: JSON.stringify({ my_id: myId, peer_id: chatPeerId, since_id: 0 }),
      });
      const feed = $("chat-messages");
      feed.replaceChildren();
      const msgs = data.messages || [];
      if (!msgs.length) {
        const p = document.createElement("p");
        p.style.cssText = "color:#94a3b8;font-size:12.5px;text-align:center;margin:auto;";
        p.textContent = "Inicia una conversación previa con el usuario antes de tomar el control remoto.";
        feed.append(p);
        return;
      }
      for (const m of msgs) {
        const div = document.createElement("div");
        const mine = m.sender_id === myId;
        div.className = "chat-bubble" + (mine ? " mine" : "");
        const dt = m.created_at ? new Date(m.created_at * 1000).toLocaleString("es-CL", { dateStyle: "short", timeStyle: "short" }) : "";
        const meta = document.createElement("div");
        meta.className = "cb-meta";
        const sSpan = document.createElement("strong");
        sSpan.textContent = mine ? "Tú" : (m.sender_name || formatId(chatPeerId));
        const tSpan = document.createElement("span");
        tSpan.textContent = dt;
        meta.append(sSpan, tSpan);
        const body = document.createElement("div");
        body.textContent = m.text;
        div.append(meta, body);
        feed.append(div);
      }
      feed.scrollTop = feed.scrollHeight;
    } catch (_) {}
  }

  function openPreChatModal(deviceId, name) {
    chatPeerId = String(deviceId || "").replace(/\D/g, "");
    chatPeerName = name || formatId(chatPeerId);
    $("chat-modal-title").textContent = `Chat · ${chatPeerName} (${formatId(chatPeerId)})`;
    $("chat-input").value = "";
    $("modal-chat").classList.remove("hidden");
    refreshPreChat();
    if (chatPollTimer) clearInterval(chatPollTimer);
    chatPollTimer = setInterval(() => {
      if (!$("modal-chat").classList.contains("hidden")) refreshPreChat();
    }, 3000);
    $("chat-input").focus();
  }

  $("form-chat")?.addEventListener("submit", async (e) => {
    e.preventDefault();
    const text = $("chat-input").value.trim();
    if (!text || !chatPeerId) return;
    $("chat-input").value = "";
    try {
      await api("/api/account/chat/send", {
        method: "POST",
        body: JSON.stringify({
          sender_id: portalTechChatId(),
          recipient_id: chatPeerId,
          sender_name: session?.user?.display_name || session?.user?.username || "Técnico",
          text,
        }),
      });
      await refreshPreChat();
    } catch (_) {}
  });

  // ==================== 2FA (TOTP) MODAL ====================
  function open2faModal() {
    const enabled = Boolean(session?.user?.totp_enabled);
    pendingTotpSecret = "";
    $("tfa-alert").className = "alert hidden";
    $("tfa-setup-box").classList.add("hidden");
    $("tfa-enable-trigger").classList.toggle("hidden", enabled);
    $("form-2fa-disable").classList.toggle("hidden", !enabled);
    $("tfa-status-text").textContent = enabled
      ? "Tu cuenta está protegida con verificación en dos pasos (TOTP)."
      : "Protege tu cuenta solicitando un código temporal de 6 dígitos (Google Authenticator / Authy) cada vez que inicies sesión.";
    $("modal-2fa").classList.remove("hidden");
  }
  $("btn-2fa")?.addEventListener("click", open2faModal);
  $("btn-start-2fa-setup")?.addEventListener("click", async () => {
    $("tfa-alert").className = "alert hidden";
    try {
      const res = await api("/api/account/2fa/setup", { method: "POST", body: "{}" });
      pendingTotpSecret = res.secret;
      $("tfa-secret-code").textContent = res.secret;
      $("tfa-qr-img").src = `https://api.qrserver.com/v1/create-qr-code/?size=180x180&data=${encodeURIComponent(res.otpauth_uri)}`;
      $("tfa-enable-trigger").classList.add("hidden");
      $("tfa-setup-box").classList.remove("hidden");
      $("tfa-verify-code").value = "";
      $("tfa-verify-code").focus();
    } catch (err) {
      $("tfa-alert").textContent = translateError(err.message);
      $("tfa-alert").className = "alert error";
    }
  });
  $("form-2fa-verify")?.addEventListener("submit", async (e) => {
    e.preventDefault();
    try {
      await api("/api/account/2fa/verify", {
        method: "POST",
        body: JSON.stringify({ secret: pendingTotpSecret, code: $("tfa-verify-code").value.trim() }),
      });
      if (session?.user) { session.user.totp_enabled = true; saveStoredSession(session); showPortal(); }
      open2faModal();
      $("tfa-alert").textContent = "2FA activado correctamente.";
      $("tfa-alert").className = "alert ok";
    } catch (err) {
      $("tfa-alert").textContent = translateError(err.message);
      $("tfa-alert").className = "alert error";
    }
  });
  $("form-2fa-disable")?.addEventListener("submit", async (e) => {
    e.preventDefault();
    try {
      const val = $("tfa-disable-pw").value.trim();
      await api("/api/account/2fa/disable", {
        method: "POST",
        body: JSON.stringify({ password: val, code: val }),
      });
      $("tfa-disable-pw").value = "";
      if (session?.user) { session.user.totp_enabled = false; saveStoredSession(session); showPortal(); }
      open2faModal();
      $("tfa-alert").textContent = "2FA desactivado.";
      $("tfa-alert").className = "alert ok";
    } catch (err) {
      $("tfa-alert").textContent = translateError(err.message);
      $("tfa-alert").className = "alert error";
    }
  });

  // ==================== SESSION REPORTS MODAL ====================
  function fmtDur(sec) {
    const s = Math.max(0, Number(sec || 0));
    const h = Math.floor(s / 3600);
    const m = Math.floor((s % 3600) / 60);
    const r = s % 60;
    if (h > 0) return `${h}h ${String(m).padStart(2, "0")}m`;
    if (m > 0) return `${m}m ${String(r).padStart(2, "0")}s`;
    return `${r}s`;
  }
  function buildPortalRepQs() {
    const p = new URLSearchParams();
    const fromD = $("prep-from")?.value;
    const toD = $("prep-to")?.value;
    const comp = ($("prep-company")?.value || "").trim();
    const dev = ($("prep-device")?.value || "").replace(/\D/g, "");
    if (fromD) p.set("from", String(Math.floor(new Date(fromD + "T00:00:00").getTime() / 1000)));
    if (toD) p.set("to", String(Math.floor(new Date(toD + "T23:59:59").getTime() / 1000)));
    if (comp) p.set("company", comp);
    if (dev) p.set("device_id", dev);
    return p.toString();
  }
  async function loadPortalReports() {
    try {
      const qs = buildPortalRepQs();
      const data = await api("/api/account/sessions" + (qs ? "?" + qs : ""));
      lastPortalReports = data.sessions || [];
      const totalSecs = Number(data.total_duration_seconds || 0);
      $("prep-kpi-count").textContent = String(lastPortalReports.length);
      $("prep-kpi-hours").textContent = fmtDur(totalSecs);
      $("prep-kpi-avg").textContent = lastPortalReports.length ? fmtDur(Math.round(totalSecs / lastPortalReports.length)) : "0s";
      const tbody = $("prep-rows");
      tbody.replaceChildren();
      if (!lastPortalReports.length) {
        const tr = document.createElement("tr");
        const td = document.createElement("td");
        td.colSpan = 7; td.style.cssText = "text-align:center;color:#94a3b8;padding:18px;";
        td.textContent = "Aún no hay sesiones registradas en este periodo.";
        tr.append(td); tbody.append(tr);
        return;
      }
      for (const r of lastPortalReports) {
        const tr = document.createElement("tr");
        const cols = [
          r.started_at ? new Date(r.started_at * 1000).toLocaleString("es-CL") : "—",
          `${r.company_name || "—"} / ${r.folder_name || "—"}`,
          `${r.device_name || r.device_id} (${formatId(r.device_id)})`,
          fmtDur(r.duration_seconds),
          `${r.source} · ${r.view_only ? "Solo ver" : "Control"}`,
          r.notes || "—",
        ];
        for (const c of cols) { const td = document.createElement("td"); td.textContent = c; tr.append(td); }
        const tdAct = document.createElement("td");
        const nb = document.createElement("button");
        nb.type = "button"; nb.className = "btn sm"; nb.textContent = "Nota";
        nb.addEventListener("click", async () => {
          const val = window.prompt("Nota de cierre del soporte:", r.notes || "");
          if (val === null) return;
          await api(`/api/account/sessions/${r.id}/notes`, { method: "POST", body: JSON.stringify({ notes: val }) });
          await loadPortalReports();
        });
        tdAct.append(nb); tr.append(tdAct);
        tbody.append(tr);
      }
    } catch (err) {
      showPortalAlert(translateError(err.message));
    }
  }
  $("btn-reports")?.addEventListener("click", () => {
    $("modal-reports").classList.remove("hidden");
    loadPortalReports();
  });
  $("form-prep-filter")?.addEventListener("submit", (e) => { e.preventDefault(); loadPortalReports(); });
  $("prep-export-csv")?.addEventListener("click", async () => {
    try {
      const qs = buildPortalRepQs();
      const res = await fetch("/api/account/sessions/export.csv" + (qs ? "?" + qs : ""), {
        headers: { Authorization: `Bearer ${session.token}` },
      });
      const blob = await res.blob();
      const a = document.createElement("a");
      a.href = URL.createObjectURL(blob);
      a.download = "torobyte-reporte-sesiones.csv";
      a.click();
      setTimeout(() => URL.revokeObjectURL(a.href), 1500);
    } catch (_) {}
  });
  $("prep-print-pdf")?.addEventListener("click", () => {
    const w = window.open("", "_blank", "width=980,height=720");
    if (!w) return;
    const totalSecs = lastPortalReports.reduce((a, b) => a + Number(b.duration_seconds || 0), 0);
    const esc = (s) => String(s || "").replace(/[&<>"]/g, (c) => ({ "&": "&amp;", "<": "&lt;", ">": "&gt;", '"': "&quot;" }[c]));
    const rows = lastPortalReports.map((r) => `<tr><td>${esc(r.started_at ? new Date(r.started_at * 1000).toLocaleString("es-CL") : "")}</td><td>${esc(r.company_name || r.folder_name)}</td><td>${esc(r.device_name || r.device_id)} (${esc(formatId(r.device_id))})</td><td>${esc(fmtDur(r.duration_seconds))}</td><td>${esc(r.notes || "")}</td></tr>`).join("");
    w.document.write(`<!doctype html><html lang="es"><head><meta charset="utf-8"><title>Reporte de Soporte</title><style>body{font-family:system-ui,sans-serif;padding:24px;color:#0f172a}table{width:100%;border-collapse:collapse;font-size:12px}th,td{border:1px solid #cbd5e1;padding:7px}th{background:#f1f5f9}</style></head><body><h2>Torobyte Remoto — Informe de Horas de Soporte</h2><p>Técnico: <strong>${esc(session?.user?.display_name || session?.user?.username)}</strong> · Sesiones: <strong>${lastPortalReports.length}</strong> · Total: <strong>${esc(fmtDur(totalSecs))}</strong></p><table><thead><tr><th>Inicio</th><th>Empresa</th><th>Equipo</th><th>Duración</th><th>Notas</th></tr></thead><tbody>${rows}</tbody></table><script>window.onload=function(){window.print();};</script></body></html>`);
    w.document.close();
  });

  // ==================== DIAGNOSTICS & HEADLESS ACTIONS MODAL ====================
  async function refreshDiagnostics() {
    if (!diagDeviceId) return;
    try {
      const data = await api(`/api/account/devices/${diagDeviceId}/diagnostics`);
      const tel = data.telemetry;
      const metricsEl = $("diag-metrics");
      if (!tel) {
        metricsEl.innerHTML = `<div style="grid-column:1/-1;color:#64748b;font-size:12.5px;padding:10px;background:#f8fafc;border-radius:8px;border:1px solid #e2e8f0;">Sin telemetría recibida aún (requiere Torobyte Remoto v2.3.0+ en el equipo remoto). Estado de red: <strong>${data.online ? "En línea" : "Desconectado"}</strong>.</div>`;
      } else {
        const ramPct = tel.ram_total_mb > 0 ? Math.min(100, Math.round((tel.ram_used_mb / tel.ram_total_mb) * 100)) : 0;
        const diskPct = tel.disk_total_gb > 0 ? Math.min(100, Math.round((tel.disk_used_gb / tel.disk_total_gb) * 100)) : 0;
        const cpuPct = Math.min(100, Math.round(tel.cpu_percent || 0));
        const upH = Math.floor((tel.uptime_seconds || 0) / 3600);
        const upM = Math.floor(((tel.uptime_seconds || 0) % 3600) / 60);
        metricsEl.innerHTML = `
          <div class="dmet"><small>CPU</small><strong>${cpuPct}%</strong><div class="dbar"><span style="width:${cpuPct}%"></span></div></div>
          <div class="dmet"><small>RAM</small><strong>${(tel.ram_used_mb / 1024).toFixed(1)} / ${(tel.ram_total_mb / 1024).toFixed(1)} GB (${ramPct}%)</strong><div class="dbar"><span style="width:${ramPct}%"></span></div></div>
          <div class="dmet"><small>Disco</small><strong>${Number(tel.disk_used_gb || 0).toFixed(0)} / ${Number(tel.disk_total_gb || 0).toFixed(0)} GB (${diskPct}%)</strong><div class="dbar"><span style="width:${diskPct}%"></span></div></div>
          <div class="dmet"><small>Sistema / Agente</small><strong>${tel.os_name || "—"} ${tel.os_version || ""}</strong><div style="font-size:11px;color:#64748b;">App v${tel.app_version || "—"} · Uptime ${upH}h ${upM}m</div></div>
          <div class="dmet"><small>Usuario / Host</small><strong>${tel.hostname || "—"}</strong><div style="font-size:11px;color:#64748b;">${tel.logged_user || "—"} · IP ${tel.ip_local || "—"}</div></div>
        `;
      }
      const listEl = $("diag-cmd-list");
      listEl.replaceChildren();
      const cmds = data.commands || [];
      if (!cmds.length) {
        const p = document.createElement("p");
        p.style.cssText = "font-size:12px;color:#94a3b8;text-align:center;";
        p.textContent = "Usa los botones superiores para actualizar el agente o ejecutar diagnósticos sin abrir el escritorio.";
        listEl.append(p);
      } else {
        for (const c of cmds) {
          const item = document.createElement("div");
          item.className = "diag-cmd-item";
          const head = document.createElement("div");
          head.className = "diag-cmd-head";
          head.textContent = `#${c.id} · ${c.command_type}${c.command_arg ? " " + c.command_arg : ""} · [${c.status}] · por ${c.requested_by}`;
          const pre = document.createElement("pre");
          pre.className = "diag-cmd-out";
          pre.textContent = c.output || (c.status === "pending" ? "Esperando que el equipo recoja la orden (≤15s)..." : c.status === "running" ? "Ejecutando en el equipo remoto..." : "(sin salida)");
          item.append(head, pre);
          listEl.append(item);
        }
      }
    } catch (err) {
      $("diag-alert").textContent = translateError(err.message);
      $("diag-alert").className = "alert error";
    }
  }
  function openDiagnosticsModal(deviceId, name) {
    diagDeviceId = String(deviceId || "").replace(/\D/g, "");
    diagDeviceName = name || formatId(diagDeviceId);
    $("diag-title").textContent = `🩺 Diagnóstico · ${diagDeviceName}`;
    $("diag-subtitle").textContent = `ID ${formatId(diagDeviceId)} · Telemetría en vivo y acciones remotas`;
    $("diag-alert").className = "alert hidden";
    const isViewer = session?.user?.role === "viewer";
    $("diag-actions-bar").classList.toggle("hidden", isViewer);
    $("form-diag-shell").classList.toggle("hidden", isViewer);
    $("modal-diag").classList.remove("hidden");
    refreshDiagnostics();
    if (diagPollTimer) clearInterval(diagPollTimer);
    diagPollTimer = setInterval(() => {
      if (!$("modal-diag").classList.contains("hidden")) refreshDiagnostics();
    }, 3500);
  }
  $("diag-refresh")?.addEventListener("click", refreshDiagnostics);
  async function queueDiagCommand(cmdType, cmdArg = "") {
    if (!diagDeviceId) return;
    $("diag-alert").className = "alert hidden";
    try {
      await api(`/api/account/devices/${diagDeviceId}/command`, {
        method: "POST",
        body: JSON.stringify({ command_type: cmdType, command_arg: cmdArg }),
      });
      await refreshDiagnostics();
    } catch (err) {
      $("diag-alert").textContent = translateError(err.message);
      $("diag-alert").className = "alert error";
    }
  }
  document.querySelectorAll("[data-diag-cmd]").forEach((btn) => {
    btn.addEventListener("click", () => {
      const cmd = btn.getAttribute("data-diag-cmd");
      const arg = btn.getAttribute("data-diag-arg") || "";
      if (cmd === "remote_update" && !window.confirm("¿Enviar orden de actualización remota silenciosa a este equipo?")) return;
      queueDiagCommand(cmd, arg);
    });
  });
  $("form-diag-shell")?.addEventListener("submit", async (e) => {
    e.preventDefault();
    const arg = $("diag-shell-input").value.trim();
    if (!arg) return;
    $("diag-shell-input").value = "";
    await queueDiagCommand("shell", arg);
  });

  // AdminLTE v4 Theme & Sidebar Controls
  (function initPortalLteChrome() {
    const applyTheme = (mode) => {
      document.documentElement.setAttribute("data-theme", mode);
      const btn = $("portal-theme-toggle");
      if (btn) btn.textContent = mode === "dark" ? "☀️" : "🌙";
    };
    applyTheme(localStorage.getItem("torobyte_portal_theme") || "light");
    $("portal-theme-toggle")?.addEventListener("click", () => {
      const next = document.documentElement.getAttribute("data-theme") === "dark" ? "light" : "dark";
      localStorage.setItem("torobyte_portal_theme", next);
      applyTheme(next);
    });
    if (localStorage.getItem("torobyte_portal_sidebar_collapsed") === "1") {
      document.body.classList.add("portal-sidebar-collapsed");
    }
    $("portal-sidebar-toggle")?.addEventListener("click", () => {
      if (window.innerWidth < 900) {
        document.body.classList.toggle("portal-sidebar-mobile-open");
      } else {
        document.body.classList.toggle("portal-sidebar-collapsed");
        localStorage.setItem(
          "torobyte_portal_sidebar_collapsed",
          document.body.classList.contains("portal-sidebar-collapsed") ? "1" : "0"
        );
      }
    });
  })();

  // Auto-refresh online status every 20s while visible
  setInterval(() => {
    if (session && !document.hidden) refresh();
  }, 20000);

  // Boot
  applyWhiteLabelBranding();
  session = loadStoredSession();
  if (session) {
    showPortal();
    refresh();
    loadSoporteRapidoProfile();
  } else {
    showLogin("");
  }
})();
