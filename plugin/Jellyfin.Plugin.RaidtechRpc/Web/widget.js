/*
 * Raidtech RPC — widget Jellyfin
 * Bouton Discord flottant, panneau (pause, pause temporaire, aperçu, déliaison), section du
 * profil et fenêtre de bienvenue. Toutes les requêtes passent par /RaidtechRpc/* du plugin,
 * authentifiées par la session Jellyfin de l'utilisateur.
 */
(function () {
    'use strict';
    if (window.__raidtechRpc) return;
    window.__raidtechRpc = true;

    var DISCORD_PATH = 'M20.317 4.3698a19.7913 19.7913 0 00-4.8851-1.5152.0741.0741 0 00-.0785.0371c-.211.3753-.4447.8648-.6083 1.2495-1.8447-.2762-3.68-.2762-5.4868 0-.1636-.3933-.4058-.8742-.6177-1.2495a.077.077 0 00-.0785-.037 19.7363 19.7363 0 00-4.8852 1.515.0699.0699 0 00-.0321.0277C.5334 9.0458-.319 13.5799.0992 18.0578a.0824.0824 0 00.0312.0561c2.0528 1.5076 4.0413 2.4228 5.9929 3.0294a.0777.0777 0 00.0842-.0276c.4616-.6304.8731-1.2952 1.226-1.9942a.076.076 0 00-.0416-.1057c-.6528-.2476-1.2743-.5495-1.8722-.8923a.077.077 0 01-.0076-.1277c.1258-.0943.2517-.1923.3718-.2914a.0743.0743 0 01.0776-.0105c3.9278 1.7933 8.18 1.7933 12.0614 0a.0739.0739 0 01.0785.0095c.1202.099.246.1981.3728.2924a.077.077 0 01-.0066.1276 12.2986 12.2986 0 01-1.873.8914.0766.0766 0 00-.0407.1067c.3604.698.7719 1.3628 1.225 1.9932a.076.076 0 00.0842.0286c1.961-.6067 3.9495-1.5219 6.0023-3.0294a.077.077 0 00.0313-.0552c.5004-5.177-.8382-9.6739-3.5485-13.6604a.061.061 0 00-.0312-.0286zM8.02 15.3312c-1.1825 0-2.1569-1.0857-2.1569-2.419 0-1.3332.9555-2.4189 2.157-2.4189 1.2108 0 2.1757 1.0952 2.1568 2.419 0 1.3332-.9555 2.4189-2.1569 2.4189zm7.9748 0c-1.1825 0-2.1569-1.0857-2.1569-2.419 0-1.3332.9554-2.4189 2.1569-2.4189 1.2108 0 2.1757 1.0952 2.1568 2.419 0 1.3332-.946 2.4189-2.1568 2.4189Z';

    function discordSvg(size) {
        return '<svg viewBox="0 0 24 24" width="' + size + '" height="' + size + '" aria-hidden="true"><path fill="currentColor" d="' + DISCORD_PATH + '"/></svg>';
    }

    function esc(s) {
        return String(s == null ? '' : s).replace(/[&<>"']/g, function (c) {
            return { '&': '&amp;', '<': '&lt;', '>': '&gt;', '"': '&quot;', "'": '&#39;' }[c];
        });
    }

    // ------------------------------------------------------------------ styles

    var css = [
        '.rrpc-fab{position:fixed;right:22px;bottom:22px;z-index:9990;width:54px;height:54px;border-radius:50%;border:0;cursor:pointer;',
        'background:#5865F2;color:#fff;display:flex;align-items:center;justify-content:center;box-shadow:0 6px 20px rgba(0,0,0,.45);',
        'transition:transform .15s ease,box-shadow .15s ease}',
        '.rrpc-fab:hover{transform:translateY(-2px) scale(1.04);box-shadow:0 10px 26px rgba(0,0,0,.5)}',
        '.rrpc-fab:focus-visible{outline:3px solid #fff;outline-offset:3px}',
        '.rrpc-dot{position:absolute;right:2px;bottom:2px;width:15px;height:15px;border-radius:50%;border:3px solid #101010;background:#80848e}',
        '.rrpc-dot.on{background:#23a55a}.rrpc-dot.paused{background:#f0b232}.rrpc-dot.off{background:#80848e}',
        '.rrpc-panel{position:fixed;right:22px;bottom:88px;z-index:9991;width:340px;max-width:calc(100vw - 32px);max-height:calc(100vh - 120px);overflow:auto;',
        'background:#1e1f22;color:#dbdee1;border-radius:14px;box-shadow:0 14px 40px rgba(0,0,0,.6);font-family:inherit;font-size:14px;',
        'transform-origin:bottom right;animation:rrpc-pop .14s ease-out}',
        '@keyframes rrpc-pop{from{opacity:0;transform:scale(.94)}to{opacity:1;transform:none}}',
        '.rrpc-head{display:flex;align-items:center;gap:10px;padding:14px 16px;background:#5865F2;color:#fff;border-radius:14px 14px 0 0}',
        '.rrpc-head b{font-size:15px;flex:1}.rrpc-x{background:none;border:0;color:#fff;font-size:22px;line-height:1;cursor:pointer;opacity:.85}',
        '.rrpc-body{padding:14px 16px 16px}',
        '.rrpc-muted{color:#949ba4;font-size:13px}',
        '.rrpc-status{display:flex;align-items:center;gap:8px;margin:0 0 12px}',
        '.rrpc-pill{display:inline-block;width:10px;height:10px;border-radius:50%}',
        '.rrpc-card{background:#111214;border-radius:10px;padding:10px;margin:0 0 14px}',
        '.rrpc-card small{display:block;color:#949ba4;font-size:11px;font-weight:600;text-transform:uppercase;letter-spacing:.02em;margin-bottom:8px}',
        '.rrpc-act{display:flex;gap:10px;align-items:center}',
        '.rrpc-poster{position:relative;flex:none;width:64px;height:64px;border-radius:8px;background:#2b2d31 center/cover no-repeat}',
        // Petite icône identique à celle de la carte Discord (logo Jellyfin / pause), posée sur un
        // disque de la couleur de fond comme le fait Discord.
        '.rrpc-badge{position:absolute;right:-6px;bottom:-6px;width:26px;height:26px;box-sizing:border-box;padding:2px;border-radius:50%;background:#111214;object-fit:contain}',
        '.rrpc-act b{display:block;color:#f2f3f5;font-size:14px;white-space:nowrap;overflow:hidden;text-overflow:ellipsis}',
        '.rrpc-act span{display:block;color:#b5bac1;font-size:13px;white-space:nowrap;overflow:hidden;text-overflow:ellipsis}',
        '.rrpc-btn{display:block;width:100%;box-sizing:border-box;margin:0 0 8px;padding:10px 12px;border-radius:8px;border:0;cursor:pointer;',
        'font:inherit;font-weight:600;text-align:center;text-decoration:none;background:#5865F2;color:#fff}',
        '.rrpc-btn:hover{filter:brightness(1.1)}',
        '.rrpc-btn.sec{background:#2b2d31;color:#dbdee1}.rrpc-btn.danger{background:transparent;color:#f23f43;border:1px solid #f23f4366}',
        '.rrpc-row{display:flex;gap:8px}.rrpc-row .rrpc-btn{flex:1}',
        '.rrpc-modal-bg{position:fixed;inset:0;z-index:9995;background:rgba(0,0,0,.6);display:flex;align-items:center;justify-content:center;padding:16px}',
        '.rrpc-modal{width:420px;max-width:100%;background:#1e1f22;color:#dbdee1;border-radius:16px;overflow:hidden;box-shadow:0 20px 60px rgba(0,0,0,.7);animation:rrpc-pop .16s ease-out}',
        '.rrpc-modal .rrpc-hero{background:linear-gradient(135deg,#5865F2,#AA5CC3 55%,#00A4DC);color:#fff;padding:22px;display:flex;gap:14px;align-items:center}',
        '.rrpc-modal .rrpc-hero h3{margin:0;font-size:18px}',
        '.rrpc-modal .rrpc-body p{margin:0 0 14px;line-height:1.45}',
        '.rrpc-link{background:none;border:0;color:#949ba4;cursor:pointer;font:inherit;font-size:13px;text-decoration:underline;padding:4px}',
        // !important : certains thèmes Jellyfin restylent tous les boutons (colonne, centré).
        '.rrpc-prefs{display:flex!important;flex-direction:row!important;align-items:center!important;justify-content:flex-start!important;',
        'gap:14px;width:100%;box-sizing:border-box;padding:14px 16px!important;margin:0 0 16px!important;border-radius:12px!important;',
        'background:rgba(88,101,242,.16)!important;border:1px solid rgba(88,101,242,.45)!important;cursor:pointer;color:inherit;',
        'font:inherit;font-size:1em;text-align:left!important;min-height:0!important;height:auto!important}',
        '.rrpc-prefs .rrpc-ico{flex:none;width:40px;height:40px;margin:0!important;border-radius:50%;background:#5865F2;color:#fff;display:flex;align-items:center;justify-content:center}',
        '.rrpc-prefs .rrpc-txt{display:block;text-align:left}',
        '.rrpc-prefs b{display:block}.rrpc-prefs .rrpc-txt span{display:block;opacity:.75;font-size:.9em}'
    ].join('');

    function injectStyle() {
        if (document.getElementById('rrpc-style')) return;
        var s = document.createElement('style');
        s.id = 'rrpc-style';
        s.textContent = css;
        document.head.appendChild(s);
    }

    // ------------------------------------------------------------------ session Jellyfin

    function session() {
        var api = window.ApiClient;
        try {
            if (api && api.accessToken && api.accessToken() && api.getCurrentUserId && api.getCurrentUserId()) {
                return { token: api.accessToken(), userId: api.getCurrentUserId(), base: api.serverAddress ? api.serverAddress() : '' };
            }
        } catch (e) { /* ignore */ }
        try {
            var creds = JSON.parse(localStorage.getItem('jellyfin_credentials') || 'null');
            var srv = creds && creds.Servers && creds.Servers[0];
            if (srv && srv.AccessToken && srv.UserId) {
                return { token: srv.AccessToken, userId: srv.UserId, base: srv.ManualAddress || srv.LocalAddress || '' };
            }
        } catch (e) { /* ignore */ }
        return null;
    }

    function baseUrl(s) {
        if (s && s.base) return s.base.replace(/\/$/, '');
        var i = location.pathname.toLowerCase().indexOf('/web/');
        return location.origin + (i > 0 ? location.pathname.substring(0, i) : '');
    }

    function api(method, path) {
        var s = session();
        if (!s) return Promise.reject({ status: 401 });
        return fetch(baseUrl(s) + '/RaidtechRpc/' + path, {
            method: method,
            headers: { 'Authorization': 'MediaBrowser Token="' + s.token + '"', 'Accept': 'application/json' }
        }).then(function (r) {
            return r.json().catch(function () { return {}; }).then(function (j) {
                if (!r.ok) throw { status: r.status, body: j };
                return j;
            });
        });
    }

    // ------------------------------------------------------------------ état

    var state = { status: null, error: null, open: false, user: null, busy: false };
    var fab, panel, modal;

    function sharingOf(st) {
        if (!st || !st.linked) return 'off';
        return st.sharing === 'on' ? 'on' : 'paused';
    }

    function refresh() {
        return api('GET', 'Status').then(function (st) {
            state.status = st;
            state.error = null;
            render();
            maybePrompt();
        }).catch(function (e) {
            if (e && e.status === 401) { state.status = null; render(); return; }
            state.error = (e && e.body && e.body.error) || 'unavailable';
            render();
        });
    }

    function act(method, path) {
        state.busy = true;
        renderPanel();
        return api(method, path).catch(function () { /* l'état est relu juste après */ })
            .then(refresh).then(function () { state.busy = false; renderPanel(); });
    }

    // ------------------------------------------------------------------ liaison
    //
    // Deux étapes, enchaînées automatiquement :
    //  1. (si besoin) lier Discord au compte Jellyfin via JellyfinSecurity (Authentik → Discord) ;
    //  2. activer le statut : liaison OAuth du service raidtech-rpc (prompt=none, sans écran).

    function openPopup(message) {
        // Ouverte immédiatement (dans le clic) sinon le navigateur la bloque, puis redirigée.
        var w = window.open('', 'raidtech-rpc-link', 'width=520,height=780');
        if (w) {
            try {
                w.document.write('<title>Discord</title><body style="background:#1e1f22;color:#dbdee1;font:16px system-ui;display:flex;align-items:center;justify-content:center;height:90vh">' + message + '</body>');
            } catch (e) { /* ignore */ }
        }
        return w;
    }

    function watchPopup(w) {
        var t = setInterval(function () {
            if (w.closed) { clearInterval(t); refresh(); }
        }, 1000);
    }

    // Étape 2. fromClick = false quand elle est lancée automatiquement après l'étape 1 :
    // une fenêtre ouverte sans clic peut être bloquée, on propose alors un bouton.
    function startLink(fromClick) {
        var w = openPopup('Activation du statut Discord…');
        if (!w && fromClick === false) {
            state.pendingStep2 = true;
            state.open = true;
            renderPanel();
            return;
        }
        state.pendingStep2 = false;
        api('POST', 'Link').then(function (r) {
            if (!r.url) throw r;
            if (w && !w.closed) { w.location.href = r.url; watchPopup(w); }
            else location.href = r.url; // applis sans fenêtres secondaires
        }).catch(function () {
            if (w && !w.closed) w.close();
            state.error = 'link_failed';
            renderPanel();
        });
    }

    // Étape 1 : liaison Discord ↔ Jellyfin par le plugin JellyfinSecurity (route LinkBegin).
    function startJellyfinLink() {
        var s = session();
        var provider = (state.status && state.status.oidcProviderId) || 'connect-with-discord';
        var w = openPopup('Connexion à Discord…');
        fetch(baseUrl(s) + '/TwoFactorAuth/Oidc/LinkBegin/' + encodeURIComponent(provider), {
            method: 'POST',
            headers: { 'Authorization': 'MediaBrowser Token="' + s.token + '"', 'Accept': 'application/json' }
        }).then(function (r) {
            return r.json().then(function (j) { if (!r.ok || !j.authUrl) throw j; return j; });
        }).then(function (j) {
            state.linkingJellyfin = true;
            if (w && !w.closed) w.location.href = j.authUrl;
            else location.href = j.authUrl;
        }).catch(function () {
            if (w && !w.closed) w.close();
            state.error = 'link_failed';
            renderPanel();
        });
    }

    function startAnyLink() {
        state.error = null;
        if (state.status && state.status.eligible) startLink(true);
        else startJellyfinLink();
    }

    window.addEventListener('message', function (ev) {
        if (ev.data === 'raidtech-rpc:linked') { refresh(); return; }
        // Résultat de JellyfinSecurity (même origine que Jellyfin) : on enchaîne sur l'étape 2.
        if (ev.origin === location.origin && ev.data && ev.data.type === 'tfa-link-oidc' && state.linkingJellyfin) {
            state.linkingJellyfin = false;
            if (ev.data.success) {
                setTimeout(function () { startLink(false); }, 900); // laisse la fenêtre précédente se fermer
            } else {
                state.error = 'link_failed';
                state.open = true;
                renderPanel();
            }
        }
    });

    // ------------------------------------------------------------------ bouton

    function routeHidden() {
        var r = (location.hash + ' ' + location.pathname).toLowerCase();
        if (/login|selectserver|startup|wizard|forgotpassword|\/video|#\/video/.test(r)) return true;
        var player = document.querySelector('.videoPlayerContainer');
        return !!(player && !player.classList.contains('hide') && player.offsetParent !== null);
    }

    function render() {
        var st = state.status;
        var show = !!st && st.showButton !== false && !routeHidden();
        if (!fab) {
            fab = document.createElement('button');
            fab.className = 'rrpc-fab';
            fab.type = 'button';
            fab.setAttribute('aria-label', 'Statut Discord');
            fab.innerHTML = discordSvg(28) + '<span class="rrpc-dot"></span>';
            fab.addEventListener('click', function () { togglePanel(); });
            document.body.appendChild(fab);
        }
        fab.style.display = show ? 'flex' : 'none';
        var sharing = sharingOf(st);
        fab.querySelector('.rrpc-dot').className = 'rrpc-dot ' + sharing;
        fab.title = sharing === 'on' ? 'Statut Discord : partage actif'
            : sharing === 'paused' ? 'Statut Discord : en pause' : 'Statut Discord : non lié';
        if (!show && state.open && !st) closePanel();
        renderPanel();
        renderPrefs();
    }

    // ------------------------------------------------------------------ panneau

    function togglePanel() { state.open ? closePanel() : openPanel(); }

    function openPanel() {
        state.open = true;
        renderPanel();
        refresh();
    }

    function closePanel() {
        state.open = false;
        if (panel) { panel.remove(); panel = null; }
    }

    function fmtTime(epoch) {
        var d = new Date(epoch * 1000);
        var sameDay = d.toDateString() === new Date().toDateString();
        var hm = d.toLocaleTimeString([], { hour: '2-digit', minute: '2-digit' });
        return sameDay ? hm : d.toLocaleDateString([], { weekday: 'long' }) + ' ' + hm;
    }

    function minutesUntilTomorrow8() {
        var t = new Date();
        t.setDate(t.getDate() + 1);
        t.setHours(8, 0, 0, 0);
        return Math.max(1, Math.round((t - new Date()) / 60000));
    }

    function previewHtml(st) {
        var n = st.now;
        if (!n) {
            return '<div class="rrpc-card"><small>Sur ton profil Discord</small><span class="rrpc-muted">Rien pour le moment : lance un film, un épisode ou de la musique.</span></div>';
        }
        var verb = n.type === 'listening' ? 'Écoute' : 'Regarde';
        return '<div class="rrpc-card"><small>' + verb + ' Raidtech</small><div class="rrpc-act">' +
            '<div class="rrpc-poster" style="background-image:url(\'' + esc(n.poster) + '\')">' +
            (n.smallImage ? '<img class="rrpc-badge" src="' + esc(n.smallImage) + '" alt="' + (n.paused ? 'En pause' : 'En lecture') + '">' : '') + '</div>' +
            '<div style="min-width:0"><b>' + esc(n.details) + '</b><span>' + esc(n.state) + '</span>' +
            '<span class="rrpc-muted">' + (n.paused ? 'En pause' : 'En lecture') + '</span></div></div></div>';
    }

    function panelBody() {
        var st = state.status;
        if (state.error && !st) {
            return '<p class="rrpc-muted">Le service de statut Discord est indisponible pour le moment.</p>';
        }
        if (!st) return '<p class="rrpc-muted">Chargement…</p>';

        if (!st.linked && state.pendingStep2) {
            return '<p><b>Discord est lié à ton compte Jellyfin ✅</b></p>' +
                '<p>Dernière étape : active l\'affichage sur ton profil Discord.</p>' +
                '<button class="rrpc-btn" data-a="step2">' + discordSvg(16) + '&nbsp; Activer mon statut Discord</button>';
        }
        if (!st.linked) {
            return '<p>Affiche sur ton profil Discord ce que tu regardes sur Raidtech, sans rien installer et même quand Discord est fermé.</p>' +
                (state.error === 'link_failed' ? '<p style="color:#f23f43">La liaison n\'a pas abouti, réessaie.</p>' : '') +
                '<button class="rrpc-btn" data-a="link">' + discordSvg(16) + '&nbsp; Lier mon compte Discord</button>' +
                '<p class="rrpc-muted" style="margin:6px 0 0">Discord peut mentionner la liste d\'amis : cette autorisation fait partie de son SDK, Raidtech ne s\'en sert pas.</p>';
        }

        var sharing = st.sharing, statusLine;
        if (sharing === 'on') statusLine = '<span class="rrpc-pill" style="background:#23a55a"></span> Partage actif';
        else if (sharing === 'snoozed') statusLine = '<span class="rrpc-pill" style="background:#f0b232"></span> Masqué jusqu\'à ' + esc(fmtTime(st.snoozeUntil));
        else statusLine = '<span class="rrpc-pill" style="background:#f0b232"></span> Partage en pause';

        var h = '<div class="rrpc-status">' + statusLine + '<span class="rrpc-muted" style="margin-left:auto">' + esc(st.discordName || '') + '</span></div>';
        if (sharing === 'on') h += previewHtml(st);

        if (sharing === 'on') {
            h += '<button class="rrpc-btn" data-a="toggle">Mettre en pause</button>' +
                '<div class="rrpc-row"><button class="rrpc-btn sec" data-a="snooze60">Masquer 1 h</button>' +
                '<button class="rrpc-btn sec" data-a="snoozeTomorrow">Jusqu\'à demain</button></div>';
        } else {
            h += '<button class="rrpc-btn" data-a="toggle">Reprendre le partage</button>';
        }
        h += '<button class="rrpc-btn danger" data-a="unlink">Délier mon compte Discord</button>';
        return h;
    }

    function renderPanel() {
        if (!state.open) return;
        if (!panel) {
            panel = document.createElement('div');
            panel.className = 'rrpc-panel';
            panel.setAttribute('role', 'dialog');
            panel.setAttribute('aria-label', 'Statut Discord');
            panel.addEventListener('click', onPanelClick);
            document.body.appendChild(panel);
        }
        panel.innerHTML = '<div class="rrpc-head">' + discordSvg(22) + '<b>Statut Discord</b>' +
            '<button class="rrpc-x" data-a="close" aria-label="Fermer">×</button></div>' +
            '<div class="rrpc-body"' + (state.busy ? ' style="opacity:.6;pointer-events:none"' : '') + '>' + panelBody() + '</div>';
    }

    function onPanelClick(ev) {
        var b = ev.target.closest('[data-a]');
        if (!b) return;
        switch (b.getAttribute('data-a')) {
            case 'close': closePanel(); break;
            case 'link': startAnyLink(); break;
            case 'step2': startLink(true); break;
            case 'toggle': act('POST', 'Toggle'); break;
            case 'snooze60': act('POST', 'Snooze?minutes=60'); break;
            case 'snoozeTomorrow': act('POST', 'Snooze?minutes=' + minutesUntilTomorrow8()); break;
            case 'unlink':
                if (confirm('Délier ton compte Discord ? Ton statut ne sera plus affiché.')) act('POST', 'Unlink');
                break;
        }
    }

    document.addEventListener('click', function (ev) {
        if (!state.open || !panel) return;
        if (panel.contains(ev.target) || (fab && fab.contains(ev.target))) return;
        if (ev.target.closest && ev.target.closest('.rrpc-prefs')) return;
        closePanel();
    });
    document.addEventListener('keydown', function (ev) {
        if (ev.key === 'Escape') { closePanel(); closeModal(); }
    });

    // ------------------------------------------------------------------ profil (Préférences)

    function renderPrefs() {
        var r = (location.hash + ' ' + location.pathname).toLowerCase();
        var existing = document.querySelector('.rrpc-prefs');
        if (r.indexOf('mypreferencesmenu') < 0 || !state.status) {
            if (existing && r.indexOf('mypreferencesmenu') < 0) existing.remove();
            return;
        }
        var page = document.querySelector('.page:not(.hide) .content-primary') ||
            document.querySelector('.page:not(.hide) .readOnlyContent') ||
            document.querySelector('.page:not(.hide)');
        if (!page) return;
        var st = state.status, sub;
        if (!st.linked) sub = 'Non lié — affiche ce que tu regardes sur ton profil Discord';
        else sub = st.sharing === 'on' ? 'Partage actif (' + (st.discordName || 'Discord') + ')' : 'Partage en pause';
        var html = '<div class="rrpc-ico">' + discordSvg(22) + '</div><div class="rrpc-txt"><b>Statut Discord</b><span>' + esc(sub) + '</span></div>';
        if (existing && page.contains(existing)) {
            if (existing.innerHTML !== html) existing.innerHTML = html;
            return;
        }
        if (existing) existing.remove();
        var el = document.createElement('button');
        el.type = 'button';
        el.className = 'rrpc-prefs';
        el.innerHTML = html;
        el.addEventListener('click', function (ev) { ev.stopPropagation(); openPanel(); });
        page.insertBefore(el, page.firstChild);
    }

    // ------------------------------------------------------------------ bienvenue

    function maybePrompt() {
        var st = state.status, s = session();
        if (!st || !s || !st.prompt || st.promptUsers === false || modal || routeHidden()) return;
        var key = 'rrpc-prompted-' + s.userId;
        try {
            if (sessionStorage.getItem(key)) return;
            sessionStorage.setItem(key, '1');
        } catch (e) { /* ignore */ }
        showModal(st);
    }

    function showModal(st, previewOnly) {
        var bg = document.createElement('div');
        bg.className = 'rrpc-modal-bg';
        var main = '<button class="rrpc-btn" data-m="link">' + discordSvg(16) + '&nbsp; Lier mon compte Discord</button>';
        var text = 'Montre à tes amis ce que tu regardes sur Raidtech directement sur ton profil Discord. Rien à installer, et ça marche même quand Discord est fermé.';
        bg.innerHTML = '<div class="rrpc-modal" role="dialog" aria-modal="true" aria-label="Statut Discord">' +
            '<div class="rrpc-hero">' + discordSvg(40) + '<h3>Affiche ton activité sur Discord</h3></div>' +
            '<div class="rrpc-body"><p>' + text + '</p>' + main +
            '<div class="rrpc-row"><button class="rrpc-btn sec" data-m="later">Plus tard</button></div>' +
            '<div style="text-align:center"><button class="rrpc-link" data-m="never">Ne plus me demander</button></div>' +
            '<p class="rrpc-muted" style="margin:10px 0 0">Tu pourras toujours l\'activer avec le bouton Discord en bas à droite ou depuis ton profil.</p>' +
            '</div></div>';
        bg.addEventListener('click', function (ev) {
            var b = ev.target.closest('[data-m]');
            if (!b) { if (ev.target === bg) closeModal(); return; }
            var m = b.getAttribute('data-m');
            if (previewOnly) { closeModal(); return; } // aperçu : aucun effet
            if (m === 'link') { startAnyLink(); closeModal(); }
            else if (m === 'later') { api('POST', 'Dismiss?mode=later').catch(function () {}); closeModal(); }
            else if (m === 'never') { api('POST', 'Dismiss?mode=never').catch(function () {}); closeModal(); }
        });
        document.body.appendChild(bg);
        modal = bg;
    }

    function closeModal() {
        if (modal) { modal.remove(); modal = null; }
    }

    // ------------------------------------------------------------------ boucle

    var lastUser = null, lastRoute = '', lastFetch = 0;

    function tick() {
        var s = session();
        var user = s && s.userId;
        var route = location.hash + location.pathname;
        if (user !== lastUser) { // connexion / déconnexion / changement d'utilisateur
            lastUser = user;
            state.status = null;
            closePanel();
            closeModal();
            if (user) { refresh(); lastFetch = Date.now(); }
            else render();
            return;
        }
        if (!user) return;
        // Aperçu de la fenêtre de bienvenue (pour les admins / captures), sans rien enregistrer :
        // ajouter « ?rrpc-preview=welcome » à la fin de l'URL.
        if (/rrpc-preview=welcome/.test(location.href) && !modal && state.status && !state.previewShown) {
            state.previewShown = true;
            showModal({ eligible: true }, true);
            return;
        }
        var interval = state.open ? 5000 : 60000;
        if (Date.now() - lastFetch > interval) { lastFetch = Date.now(); refresh(); return; }
        if (route !== lastRoute) { lastRoute = route; render(); }
        else if (fab) { // le lecteur vidéo peut s'ouvrir sans changer de route
            var hidden = routeHidden();
            if ((fab.style.display === 'none') !== (hidden || !state.status || state.status.showButton === false)) render();
            renderPrefs();
        }
    }

    function start() {
        injectStyle();
        setInterval(tick, 1000);
        tick();
    }

    if (document.readyState === 'loading') document.addEventListener('DOMContentLoaded', start);
    else start();
})();
