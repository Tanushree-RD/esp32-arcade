// Shared WebSocket Client, Theme Manager, Top Status Bar & Tournament Handler
(() => {
  const savedTheme = localStorage.getItem('arcade_theme') || 'light';
  document.documentElement.setAttribute('data-theme', savedTheme);
})();

window.ArcadeWS = (() => {
  let ws = null;
  let pageName = 'lobby';
  let handlers = {};
  let myRole = '...';
  let lastRoom = { p1: false, p2: false, specs: 0, v1: '', v2: '', r1: false, r2: false, s1: 0, s2: 0, g: '', tourn: null };
  let reconnectTimer = null;
  let retryMs = 600;
  let navigating = false;
  let matchAborted = false;
  let sawActiveGame = false;

  let cid = sessionStorage.getItem('arcade_cid');
  if (!cid) {
    cid = Math.random().toString(36).slice(2, 8) + Date.now().toString(36).slice(-3);
    sessionStorage.setItem('arcade_cid', cid);
  }

  function el(id) { return document.getElementById(id); }

  function getTheme() {
    return document.documentElement.getAttribute('data-theme') || 'light';
  }

  function toggleTheme() {
    const next = getTheme() === 'dark' ? 'light' : 'dark';
    document.documentElement.setAttribute('data-theme', next);
    localStorage.setItem('arcade_theme', next);
    return next;
  }

  function renderTopbar() {
    if (pageName === 'lobby') return; // Lobby uses custom 2-Player header & bottom bar
    let bar = el('topbar');
    if (!bar) {
      const app = document.querySelector('.app');
      if (!app) return;
      bar = document.createElement('header');
      bar.id = 'topbar';
      bar.className = 'topbar';
      app.prepend(bar);
    }

    const muted = window.SFX ? window.SFX.isMuted() : false;
    bar.innerHTML = `
      <div class="tb-left">
        <button id="tb-lobby" class="tb-btn lobby-btn" type="button" title="Back to Lobby">◀ Lobby</button>
        <span id="ws-dot" class="conn-dot" title="ESP32 Link"></span>
        <span id="ws-role" class="badge">...</span>
      </div>
      <div class="tb-right">
        <span class="score-pill">
          <span class="s1" id="tb-s1">0</span>
          <span class="sep">:</span>
          <span class="s2" id="tb-s2">0</span>
        </span>
        <button id="tb-mute" class="tb-btn" type="button">${muted ? '🔇' : '🔊'}</button>
      </div>
    `;

    el('tb-mute').onclick = () => {
      if (!window.SFX) return;
      const m = window.SFX.toggleMute();
      el('tb-mute').textContent = m ? '🔇' : '🔊';
    };

    el('tb-lobby').onclick = () => {
      if (window.SFX) window.SFX.click();
      if (myRole === 'P1' || myRole === 'P2') {
        send({ t: 'lobby' });
        setTimeout(() => {
          if (!navigating) {
            navigating = true;
            window.location.href = '/';
          }
        }, 350);
      } else {
        navigating = true;
        window.location.href = '/';
      }
    };

    updateTopbarState();
  }

  function updateTopbarState() {
    const dot = el('ws-dot');
    const roleEl = el('ws-role');
    const s1 = el('tb-s1');
    const s2 = el('tb-s2');
    if (dot) dot.classList.toggle('on', ws && ws.readyState === WebSocket.OPEN);
    if (roleEl) {
      roleEl.textContent = myRole;
      roleEl.className = 'badge ' + (myRole === 'P1' ? 'p1' : myRole === 'P2' ? 'p2' : myRole === 'SPEC' ? 'spec' : '');
    }
    if (s1) s1.textContent = lastRoom.s1 ?? 0;
    if (s2) s2.textContent = lastRoom.s2 ?? 0;
    updateOverlayTournament();
  }

  function ensureOverlay() {
    let ov = el('arcade-overlay');
    if (ov) return ov;
    ov = document.createElement('div');
    ov.id = 'arcade-overlay';
    ov.className = 'overlay';
    ov.innerHTML = `
      <div class="modal">
        <div id="ov-tourn" class="tourn-pill" style="display:none"></div>
        <h2 id="ov-title">Game Over</h2>
        <p id="ov-sub"></p>
        <div class="modal-actions">
          <button id="ov-rematch" class="btn btn-primary" type="button">Rematch</button>
          <button id="ov-lobby" class="btn" type="button">Lobby</button>
        </div>
      </div>
    `;
    document.body.appendChild(ov);

    el('ov-rematch').onclick = () => {
      if (window.SFX) window.SFX.click();
      const tr = lastRoom.tourn;
      if (tr && tr.active && !tr.done) {
        el('ov-rematch').disabled = true;
        el('ov-rematch').textContent = 'Launching...';
        send({ t: 'tourn_next' });
        return;
      }
      el('ov-rematch').disabled = true;
      el('ov-rematch').textContent = 'Waiting...';
      send({ t: 'rematch' });
    };
    el('ov-lobby').onclick = () => {
      if (window.SFX) window.SFX.click();
      if (myRole === 'P1' || myRole === 'P2') {
        send({ t: 'lobby' });
      } else {
        navigating = true;
        window.location.href = '/';
      }
    };
    return ov;
  }

  function updateOverlayTournament() {
    const ov = el('arcade-overlay');
    if (!ov || !ov.classList.contains('show')) return;
    const tPill = el('ov-tourn');
    const rmBtn = el('ov-rematch');
    const tr = lastRoom.tourn;
    if (tr && tr.active) {
      tPill.style.display = 'inline-block';
      if (tr.done) {
        tPill.textContent = tr.champ === 'DRAW'
          ? `🏆 TOURNAMENT TIED (${tr.w1} - ${tr.w2})`
          : `🏆 TOURNAMENT CHAMPION: ${tr.champ} (${tr.w1} - ${tr.w2})`;
        if (rmBtn && (myRole === 'P1' || myRole === 'P2')) {
          rmBtn.style.display = 'none';
        }
      } else {
        tPill.textContent = `🏆 TOURNAMENT ${tr.idx + 1}/3 • P1 ${tr.w1} - ${tr.w2} P2`;
        if (rmBtn && (myRole === 'P1' || myRole === 'P2')) {
          rmBtn.style.display = '';
          rmBtn.disabled = false;
          rmBtn.className = 'btn btn-ok';
          rmBtn.textContent = `Next Game (${tr.idx + 2}/3)`;
        }
      }
    } else {
      tPill.style.display = 'none';
    }
  }

  function triggerMatchEnded(reason) {
    if (pageName === 'lobby' || matchAborted) return;
    matchAborted = true;
    if (window.SFX) window.SFX.foul();
    if (handlers.onAbort) handlers.onAbort(reason);
    const ov = ensureOverlay();
    el('ov-title').textContent = 'MATCH ENDED';
    el('ov-sub').textContent = reason || 'Opponent left the match.';
    el('ov-rematch').style.display = 'none';
    el('ov-tourn').style.display = 'none';
    ov.classList.add('show');
  }

  function showResult(title, subtitle, allowRematch = true) {
    if (matchAborted) return;
    const ov = ensureOverlay();
    el('ov-title').textContent = title;
    el('ov-sub').textContent = subtitle || '';
    const rmBtn = el('ov-rematch');
    rmBtn.style.display = (allowRematch && (myRole === 'P1' || myRole === 'P2')) ? '' : 'none';
    rmBtn.disabled = false;
    rmBtn.className = 'btn btn-primary';
    rmBtn.textContent = 'Rematch';
    ov.classList.add('show');
    updateOverlayTournament();
  }

  function hideResult() {
    const ov = el('arcade-overlay');
    if (ov) ov.classList.remove('show');
  }

  function send(obj) {
    if (matchAborted && obj && obj.t !== 'lobby' && obj.t !== 'hello') return false;
    if (ws && ws.readyState === WebSocket.OPEN) {
      ws.send(JSON.stringify(obj));
      return true;
    }
    return false;
  }

  function connect() {
    if (navigating) return;
    const proto = location.protocol === 'https:' ? 'wss:' : 'ws:';
    const url = `${proto}//${location.host}/ws`;
    ws = new WebSocket(url);

    ws.onopen = () => {
      retryMs = 600;
      updateTopbarState();
      send({ t: 'hello', cid, page: pageName });
    };

    ws.onmessage = (ev) => {
      let msg;
      try { msg = JSON.parse(ev.data); } catch { return; }

      switch (msg.t) {
        case 'welcome':
          myRole = msg.role || 'SPEC';
          updateTopbarState();
          if (handlers.onWelcome) handlers.onWelcome(myRole, msg);
          break;

        case 'room':
          lastRoom = msg;
          updateTopbarState();
          if (pageName !== 'lobby') {
            if (msg.g === pageName) {
              sawActiveGame = true;
            } else if (sawActiveGame && !msg.g && !matchAborted && !el('arcade-overlay')?.classList.contains('show')) {
              triggerMatchEnded('Opponent returned to Lobby');
            }
          }
          if (handlers.onRoom) handlers.onRoom(msg);
          break;

        case 'match_ended':
          triggerMatchEnded(msg.reason || 'Opponent left the match');
          break;

        case 'launch':
          if (msg.g && pageName !== msg.g) {
            navigating = true;
            window.location.href = `/games/${msg.g}.html`;
          }
          break;

        case 'lobby':
          if (pageName !== 'lobby') {
            navigating = true;
            window.location.href = '/';
          }
          break;

        case 'rematch_state': {
          const rmBtn = el('ov-rematch');
          if (rmBtn && (myRole === 'P1' || myRole === 'P2') && !(lastRoom.tourn && lastRoom.tourn.active)) {
            const mine = myRole === 'P1' ? msg.p1 : msg.p2;
            const other = myRole === 'P1' ? msg.p2 : msg.p1;
            if (mine) {
              rmBtn.disabled = true;
              rmBtn.textContent = other ? 'Starting...' : 'Waiting (1/2)';
            } else if (other) {
              rmBtn.textContent = 'Accept Rematch!';
            }
          }
          if (handlers.onRematchState) handlers.onRematchState(msg);
          break;
        }

        case 'rematch_go':
          matchAborted = false;
          hideResult();
          if (handlers.onRematchGo) handlers.onRematchGo();
          break;

        case 'm':
          if (!matchAborted && handlers.onMove) handlers.onMove(msg);
          break;

        default:
          if (handlers.onMessage) handlers.onMessage(msg);
          break;
      }
    };

    ws.onclose = () => {
      updateTopbarState();
      if (handlers.onClose) handlers.onClose();
      if (!navigating) {
        clearTimeout(reconnectTimer);
        reconnectTimer = setTimeout(connect, retryMs);
        retryMs = Math.min(2500, Math.round(retryMs * 1.4));
      }
    };

    ws.onerror = () => {
      try { ws.close(); } catch {}
    };
  }

  return {
    init(page, h = {}) {
      pageName = page;
      handlers = h;
      renderTopbar();
      connect();
    },
    send,
    move: (data) => send(Object.assign({ t: 'm' }, data)),
    score: (w) => send({ t: 'score', w }),
    rematch: () => send({ t: 'rematch' }),
    goLobby: () => send({ t: 'lobby' }),
    role: () => myRole,
    isPlayer: () => myRole === 'P1' || myRole === 'P2',
    opponent: () => (myRole === 'P1' ? 'P2' : myRole === 'P2' ? 'P1' : null),
    room: () => lastRoom,
    isConnected: () => !!(ws && ws.readyState === WebSocket.OPEN),
    isAborted: () => matchAborted,
    getTheme,
    toggleTheme,
    showResult,
    hideResult
  };
})();
