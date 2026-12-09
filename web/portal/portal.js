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
      throw new Error(data.error || `http_${res.status}`);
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
  }

  function openWebConnection(deviceId, password, name) {
    const cleanId = String(deviceId || "").replace(/\D/g, "");
    if (cleanId.length !== 9) {
      showPortalAlert("El ID del equipo debe tener 9 dígitos.");
      return;
    }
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
    const pop = window.open(`/web/?popup=1&t=${Date.now()}`, `tb_remote_${cleanId}`, features);
    if (pop) pop.focus();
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
      left.innerHTML = `
        <button type="button" class="fav-star-btn" title="${d.is_favorite ? "Quitar de favoritos" : "Agregar a favoritos"}" style="background:none;border:none;cursor:pointer;font-size:18px;line-height:1;padding:2px 4px;color:${d.is_favorite ? "#f59e0b" : "#94a3b8"};">${d.is_favorite ? "★" : "☆"}</button>
        <span class="status-dot ${d.online ? "online" : ""}"></span>
        <div class="dev-info">
          <div class="dev-title">
            <strong class="d-name"></strong>
            ${selectedFolderId <= 0 ? `<span class="tag d-folder"></span>` : ""}
          </div>
          <div class="dev-meta">
            <span>ID: ${formatId(d.device_id)}</span>
            <span class="${d.online ? "is-online" : ""}">${d.online ? "● En línea" : "○ Desconectado"}</span>
            ${d.has_password ? `<span class="has-pw">Clave guardada</span>` : ""}
          </div>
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

      const connBtn = document.createElement("button");
      connBtn.type = "button";
      connBtn.className = "btn primary sm";
      connBtn.textContent = "Conectar";
      connBtn.addEventListener("click", () => openWebConnection(d.device_id, d.password, d.name));
      actions.append(connBtn);

      const chatBtn = document.createElement("button");
      chatBtn.type = "button";
      chatBtn.className = "btn sm";
      chatBtn.textContent = "Chat";
      chatBtn.title = "Chat previo con historial de 15 días";
      chatBtn.addEventListener("click", () => openPreChatModal(d.device_id, d.name));
      actions.append(chatBtn);

      if (d.canEdit) {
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
      const data = await api("/api/account/login", {
        method: "POST",
        body: JSON.stringify({
          username: $("login-username").value.trim(),
          password: $("login-password").value,
        }),
      });
      $("login-password").value = "";
      saveStoredSession({ token: data.token, user: data.user });
      showPortal();
      await refresh();
    } catch (err) {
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
