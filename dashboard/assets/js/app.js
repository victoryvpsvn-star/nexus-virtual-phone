/* AURA dashboard logic: i18n, views, chat, studio, crew, memory, settings, websocket. */
(function () {
  'use strict';

  var $ = function (sel) { return document.querySelector(sel); };
  var $$ = function (sel) { return Array.from(document.querySelectorAll(sel)); };

  /* ---------- i18n ---------- */

  var I18N = {
    en: {
      'tagline': 'AI VTuber platform',
      'nav.live': 'Live', 'nav.studio': 'Studio', 'nav.crew': 'Crew', 'nav.memory': 'Memory', 'nav.settings': 'Settings',
      'title.live': 'Live Show', 'title.studio': 'Singing Studio', 'title.crew': 'The Crew - 20 Agents', 'title.memory': 'Memory', 'title.settings': 'Settings',
      'persona': 'Model',
      'chip.emotion': 'emotion: idle', 'chip.voice': 'voice: ready',
      'trace.empty': 'agent trace will appear here',
      'chat.placeholder': 'Say something to AURA...', 'chat.send': 'Send',
      'studio.compose': 'Compose a song',
      'studio.theme': 'Theme', 'studio.themePh': 'neon city nights',
      'studio.lyrics': 'Lyrics (optional - leave empty and the Lyrics agent writes them)',
      'studio.lyricsPh': 'Write your own lyrics, one line per verse...',
      'studio.mood': 'Mood', 'studio.tempo': 'Tempo', 'studio.perform': 'Perform',
      'studio.stage': 'Stage', 'studio.download': 'Download WAV',
      'crew.stats': 'loading crew...',
      'memory.teach': 'Teach a fact', 'memory.key': 'Key', 'memory.keyPh': 'favorite-color',
      'memory.value': 'Value', 'memory.valuePh': 'neon violet', 'memory.remember': 'Remember',
      'memory.longTerm': 'Long-term memory',
      'settings.providers': 'Providers', 'settings.llm': 'LLM provider',
      'settings.baseUrl': 'Base URL', 'settings.model': 'Model',
      'settings.key': 'API key (runtime only, never stored)', 'settings.tts': 'Voice (TTS)',
      'settings.apply': 'Apply',
      'settings.note': 'Settings apply to the running server instantly. To persist them, copy .env.example to .env and restart.',
      'settings.about': 'About AURA',
      'settings.aboutText': 'AURA is an open-source AI VTuber platform: 12 persona models, a 20-agent crew that auto-assigns every task, offline speech and singing, and a holographic dashboard.',
      'settings.a1': '20 agents: plan, chat, feel, remember, compose, sing, animate, review...',
      'settings.a2': '12 persona models with unique voices and styles',
      'settings.a3': 'Offline-first: zero API keys required to run the demo',
      'settings.a4': 'MIT licensed'
    },
    vi: {
      'tagline': 'Nền tảng AI VTuber',
      'nav.live': 'Trực tiếp', 'nav.studio': 'Phòng thu', 'nav.crew': 'Đội ngũ', 'nav.memory': 'Ký ức', 'nav.settings': 'Cài đặt',
      'title.live': 'Show Trực Tiếp', 'title.studio': 'Phòng Thu Hát', 'title.crew': 'Đội Ngũ 20 Agent', 'title.memory': 'Ký ức', 'title.settings': 'Cài đặt',
      'persona': 'Model',
      'chip.emotion': 'cảm xúc: nghỉ', 'chip.voice': 'giọng nói: sẵn sàng',
      'trace.empty': 'tiến trình agent sẽ hiện ở đây',
      'chat.placeholder': 'Nói chuyện với AURA...', 'chat.send': 'Gửi',
      'studio.compose': 'Sáng tác bài hát',
      'studio.theme': 'Chủ đề', 'studio.themePh': 'đêm phố neon',
      'studio.lyrics': 'Lời nhạc (để trống để agent tự viết)',
      'studio.lyricsPh': 'Viết lời nhạc của bạn, mỗi câu một dòng...',
      'studio.mood': 'Tâm trạng', 'studio.tempo': 'Nhịp', 'studio.perform': 'Biểu diễn',
      'studio.stage': 'Sân khấu', 'studio.download': 'Tải WAV',
      'crew.stats': 'đang tải đội ngũ...',
      'memory.teach': 'Dạy AURA một thông tin', 'memory.key': 'Khoá', 'memory.keyPh': 'màu-yêu-thích',
      'memory.value': 'Giá trị', 'memory.valuePh': 'tím neon', 'memory.remember': 'Ghi nhớ',
      'memory.longTerm': 'Ký ức dài hạn',
      'settings.providers': 'Nhà cung cấp', 'settings.llm': 'Nhà cung cấp LLM',
      'settings.baseUrl': 'Base URL', 'settings.model': 'Model',
      'settings.key': 'API key (chỉ dùng tạm thời)', 'settings.tts': 'Giọng nói (TTS)',
      'settings.apply': 'Áp dụng',
      'settings.note': 'Cài đặt áp dụng ngay cho server. Để lưu vĩnh viễn, copy .env.example thành .env và khởi động lại.',
      'settings.about': 'Về AURA',
      'settings.aboutText': 'AURA là nền tảng AI VTuber mở: 12 model persona, đội ngũ 20 agent tự phân công việc, nói và hát offline, dashboard hologram.',
      'settings.a1': '20 agent: lập kế hoạch, trò chuyện, cảm xúc, ký ức, sáng tác, hát, hoạt hình, kiểm duyệt...',
      'settings.a2': '12 model persona với giọng và phong cách riêng',
      'settings.a3': 'Offline trước: không cần API key nào để chạy demo',
      'settings.a4': 'Giấy phép MIT'
    }
  };

  var lang = localStorage.getItem('aura-lang') || 'en';

  function applyLang() {
    var dict = I18N[lang] || I18N.en;
    $$('[data-i18n]').forEach(function (el) {
      var key = el.getAttribute('data-i18n');
      if (dict[key] !== undefined) el.textContent = dict[key];
    });
    $$('[data-i18n-ph]').forEach(function (el) {
      var key = el.getAttribute('data-i18n-ph');
      if (dict[key] !== undefined) el.setAttribute('placeholder', dict[key]);
    });
    $('#lang-btn').textContent = lang === 'en' ? 'VI' : 'EN';
    document.title = 'AURA - ' + (dict['title.live'] || 'AI VTuber Platform');
  }

  /* ---------- state & helpers ---------- */

  var state = {
    personaId: localStorage.getItem('aura-persona') || 'aura',
    agents: [],
    audioCtx: null
  };
  var avatar = null;

  function showToast(msg, type) {
    var box = $('#toasts');
    var el = document.createElement('div');
    el.className = 'toast ' + (type || '');
    el.textContent = msg;
    box.appendChild(el);
    setTimeout(function () { el.remove(); }, 4200);
  }

  function api(path, opts) {
    opts = opts || {};
    var init = { headers: {} };
    if (opts.method) init.method = opts.method;
    if (opts.body) {
      init.method = init.method || 'POST';
      init.headers['Content-Type'] = 'application/json';
      init.body = JSON.stringify(opts.body);
    }
    return fetch(path, init).then(function (resp) {
      return resp.json().then(function (data) {
        if (!resp.ok) {
          var detail = (data && data.detail) || resp.statusText;
          throw new Error(typeof detail === 'string' ? detail : JSON.stringify(detail));
        }
        return data;
      });
    });
  }

  /* ---------- views ---------- */

  function showView(name) {
    $$('.nav-btn').forEach(function (b) { b.classList.toggle('active', b.dataset.view === name); });
    $$('.view').forEach(function (v) { v.classList.toggle('active', v.id === 'view-' + name); });
    $('#view-title').textContent =
      (I18N[lang] && I18N[lang]['title.' + name]) || I18N.en['title.' + name] || name;
    if (name === 'crew') loadCrew();
    if (name === 'memory') loadMemory();
    if (name === 'settings') loadConfig();
  }

  /* ---------- personas ---------- */

  function loadPersonas() {
    api('/api/personas').then(function (data) {
      var sel = $('#persona-select');
      sel.innerHTML = '';
      data.personas.forEach(function (p) {
        var opt = document.createElement('option');
        opt.value = p.id;
        opt.textContent = p.name + ' - ' + p.tagline;
        if (p.id === state.personaId) opt.selected = true;
        sel.appendChild(opt);
      });
      if (!data.personas.some(function (p) { return p.id === state.personaId; })) {
        state.personaId = 'aura';
        localStorage.setItem('aura-persona', 'aura');
        sel.value = 'aura';
      }
    }).catch(function (e) { showToast('personas: ' + e.message, 'error'); });
  }

  /* ---------- chat ---------- */

  function pushMsg(role, text) {
    var feed = $('#chat-feed');
    var el = document.createElement('div');
    el.className = 'msg ' + (role === 'user' ? 'user' : 'aura');
    var who = document.createElement('span');
    who.className = 'who';
    who.textContent = role === 'user' ? 'you' : (state.personaName || 'aura');
    var body = document.createElement('span');
    body.textContent = text;
    el.appendChild(who);
    el.appendChild(body);
    feed.appendChild(el);
    feed.scrollTop = feed.scrollHeight;
  }

  function renderTrace(trace) {
    var strip = $('#trace-strip');
    strip.innerHTML = '';
    trace.forEach(function (step) {
      var chip = document.createElement('span');
      chip.className = 'trace-chip';
      chip.textContent = step.step + '. ' + step.agent + ' [' + step.kind + '] ' + step.summary;
      strip.appendChild(chip);
    });
  }

  function playAudio(b64, mime, envelope, duration) {
    try {
      var audio = new Audio('data:' + mime + ';base64,' + b64);
      if (!state.audioCtx) {
        var Ctx = window.AudioContext || window.webkitAudioContext;
        if (Ctx) state.audioCtx = new Ctx();
      }
      if (state.audioCtx) {
        var src = state.audioCtx.createMediaElementSource(audio);
        var analyser = state.audioCtx.createAnalyser();
        analyser.fftSize = 256;
        src.connect(analyser);
        analyser.connect(state.audioCtx.destination);
        var data = new Uint8Array(analyser.frequencyBinCount);
        var raf = 0;
        var tick = function () {
          analyser.getByteFrequencyData(data);
          var sum = 0;
          for (var i = 0; i < data.length; i++) sum += data[i];
          avatar.setLevel((sum / data.length) / 255);
          if (!audio.paused && !audio.ended) raf = requestAnimationFrame(tick);
        };
        audio.addEventListener('ended', function () {
          cancelAnimationFrame(raf);
          avatar.setLevel(0);
          try { src.disconnect(); analyser.disconnect(); } catch (err) { /* noop */ }
        });
        audio.play().catch(function () { avatar.setEnvelope(envelope, duration); });
        raf = requestAnimationFrame(tick);
      } else {
        avatar.setEnvelope(envelope, duration);
        audio.play().catch(function () {});
      }
    } catch (err) {
      avatar.setEnvelope(envelope, duration);
    }
  }

  function bindChat() {
    $('#chat-form').addEventListener('submit', function (e) {
      e.preventDefault();
      var input = $('#chat-input');
      var text = input.value.trim();
      if (!text) return;
      input.value = '';
      pushMsg('user', text);
      var sendBtn = $('#chat-form button');
      sendBtn.disabled = true;
      $('#chat-input').disabled = true;
      api('/api/chat', { method: 'POST', body: { text: text, persona_id: state.personaId } })
        .then(function (data) {
          state.personaName = data.persona && data.persona.name ? data.persona.name.toLowerCase() : 'aura';
          pushMsg('aura', data.reply);
          renderTrace(data.trace);
          $('#emotion-chip').textContent = (I18N[lang]['chip.emotion'] || '').split(':')[0]
            + ': ' + data.emotion.emotion + ' (' + data.emotion.intensity + ')';
          $('#tts-chip').textContent = 'voice: ' + data.tts_provider + ' ' + data.duration.toFixed(1) + 's';
          avatar.setExpression(data.expression);
          playAudio(data.audio_b64, data.mime, data.envelope, data.duration);
        })
        .catch(function (e) { showToast(e.message, 'error'); })
        .finally(function () {
          sendBtn.disabled = false;
          $('#chat-input').disabled = false;
          $('#chat-input').focus();
        });
    });
  }

  /* ---------- studio ---------- */

  function bindStudio() {
    var tempo = $('#sing-tempo');
    tempo.addEventListener('input', function () {
      $('#tempo-value').textContent = tempo.value;
    });

    $('#sing-btn').addEventListener('click', function () {
      var btn = $('#sing-btn');
      btn.disabled = true;
      btn.textContent = '...';
      $$('.p-step').forEach(function (s) { s.classList.remove('active'); });
      api('/api/sing', {
        method: 'POST',
        body: {
          theme: $('#sing-theme').value.trim(),
          lyrics: $('#sing-lyrics').value.trim() || null,
          mood: $('#sing-mood').value,
          tempo: parseInt(tempo.value, 10),
          persona_id: state.personaId
        }
      })
        .then(function (data) {
          var order = ['write_lyrics', 'compose', 'sing', 'review'];
          order.forEach(function (kind, i) {
            setTimeout(function () {
              $$('.p-step').forEach(function (s) {
                if (s.dataset.step === kind) s.classList.add('active');
              });
            }, 350 * i);
          });
          var uri = 'data:' + data.mime + ';base64,' + data.audio_b64;
          $('#sing-audio').src = uri;
          var dl = $('#sing-download');
          dl.href = uri;
          $('#sing-meta').textContent =
            data.melody.key + ' - ' + data.melody.bpm + ' bpm - ' +
            data.duration.toFixed(1) + 's - ' + data.sing_provider +
            ' | review: ' + data.review.verdict + ' (' + data.review.score + '/100)';
          avatar.setExpression(data.expression);
          avatar.setEnvelope(data.envelope, data.duration);
          $('#sing-audio').play().catch(function () {});
          showToast((lang === 'vi' ? 'Bai hat da san sang!' : 'Your song is ready!'), 'success');
        })
        .catch(function (e) { showToast(e.message, 'error'); })
        .finally(function () {
          btn.disabled = false;
          btn.textContent = I18N[lang]['studio.perform'];
        });
    });
  }

  /* ---------- crew ---------- */

  function renderCrew(agents) {
    state.agents = agents;
    var grid = $('#crew-grid');
    grid.innerHTML = '';
    agents.forEach(function (a) {
      var card = document.createElement('div');
      card.className = 'agent-card';
      card.dataset.agent = a.name;

      var h3 = document.createElement('h3');
      var dot = document.createElement('span');
      dot.className = 'status-dot online';
      var nm = document.createElement('span');
      nm.textContent = a.name;
      h3.appendChild(dot);
      h3.appendChild(nm);

      var role = document.createElement('div');
      role.className = 'role';
      role.textContent = a.role;

      var desc = document.createElement('p');
      desc.textContent = a.description;

      var kinds = document.createElement('div');
      kinds.className = 'agent-kinds';
      a.kinds.forEach(function (k) {
        var tag = document.createElement('span');
        tag.className = 'kind-tag';
        tag.textContent = k;
        kinds.appendChild(tag);
      });

      var meta = document.createElement('div');
      meta.className = 'agent-meta';
      var tasks = document.createElement('span');
      tasks.className = 'tasks';
      tasks.textContent = 'tasks: ' + a.tasks_done;
      var last = document.createElement('span');
      last.className = 'last';
      last.textContent = 'last: ' + (a.last_task || '-');
      meta.appendChild(tasks);
      meta.appendChild(last);

      card.appendChild(h3);
      card.appendChild(role);
      card.appendChild(desc);
      card.appendChild(kinds);
      card.appendChild(meta);
      grid.appendChild(card);
    });
    var total = agents.reduce(function (s, a) { return s + a.tasks_done; }, 0);
    $('#crew-stats').textContent = (lang === 'vi'
      ? agents.length + ' agent đã đăng ký - tổng ' + total + ' nhiệm vụ đã xử lý'
      : agents.length + ' agents registered - ' + total + ' tasks completed');
  }

  function loadCrew() {
    api('/api/agents').then(function (data) { renderCrew(data.agents); })
      .catch(function (e) { showToast('crew: ' + e.message, 'error'); });
  }

  /* ---------- websocket ---------- */

  function connectWS() {
    var proto = location.protocol === 'https:' ? 'wss' : 'ws';
    var ws = new WebSocket(proto + '://' + location.host + '/ws');
    var dot = $('#ws-status');
    ws.onopen = function () { dot.className = 'status-dot online'; };
    ws.onclose = function () {
      dot.className = 'status-dot offline';
      setTimeout(connectWS, 3000);
    };
    ws.onerror = function () { ws.close(); };
    ws.onmessage = function (evt) {
      try {
        var ev = JSON.parse(evt.data);
        if (ev.topic === 'hello') { renderCrew(ev.agents); return; }
        var card = document.querySelector('.agent-card[data-agent="' + (ev.agent || '') + '"]');
        if (!card) return;
        if (ev.topic === 'task.assigned') {
          card.classList.add('working');
        } else if (ev.topic === 'task.done') {
          card.classList.remove('working');
          var tasks = card.querySelector('.tasks');
          var count = parseInt((tasks.textContent || '').replace(/\D/g, ''), 10) || 0;
          tasks.textContent = 'tasks: ' + (count + 1);
          card.querySelector('.last').textContent = 'last: ' + ev.kind;
        } else if (ev.topic === 'task.error') {
          card.classList.remove('working');
        }
      } catch (err) { /* ignore malformed frames */ }
    };
  }

  /* ---------- memory ---------- */

  function loadMemory() {
    api('/api/memory?limit=80').then(function (data) {
      var list = $('#memory-list');
      list.innerHTML = '';
      data.facts.forEach(function (f) {
        var el = document.createElement('div');
        el.className = 'mem-item';
        var k = document.createElement('b');
        k.textContent = f.key;
        var v = document.createElement('span');
        v.textContent = f.value.length > 90 ? f.value.slice(0, 90) + '...' : f.value;
        el.appendChild(k);
        el.appendChild(v);
        list.appendChild(el);
      });
      if (!data.facts.length) {
        list.innerHTML = '<div class="muted">' + (lang === 'vi' ? 'Chua co ky uc nao.' : 'No memories yet.') + '</div>';
      }
      $('#memory-stats').textContent =
        data.stats.facts + ' facts / ' + data.stats.messages + ' messages stored';
    }).catch(function (e) { showToast('memory: ' + e.message, 'error'); });
  }

  function bindMemory() {
    $('#mem-add').addEventListener('click', function () {
      var key = $('#mem-key').value.trim();
      var value = $('#mem-value').value.trim();
      if (!key || !value) {
        showToast(lang === 'vi' ? 'Nhap day du khoa va gia tri.' : 'Fill in both key and value.', 'error');
        return;
      }
      api('/api/memory', { method: 'POST', body: { key: key, value: value } })
        .then(function () {
          $('#mem-key').value = '';
          $('#mem-value').value = '';
          showToast(lang === 'vi' ? 'AURA da ghi nho!' : 'AURA will remember that!', 'success');
          loadMemory();
        })
        .catch(function (e) { showToast(e.message, 'error'); });
    });
  }

  /* ---------- settings ---------- */

  function loadConfig() {
    api('/api/config').then(function (cfg) {
      $('#cfg-llm').value = cfg.llm_provider || 'offline';
      $('#cfg-base').value = cfg.llm_base_url || '';
      $('#cfg-model').value = cfg.llm_model || '';
      $('#cfg-tts').value = cfg.tts_provider || 'offline';
    }).catch(function (e) { showToast('config: ' + e.message, 'error'); });
  }

  function bindSettings() {
    $('#cfg-save').addEventListener('click', function () {
      var body = {
        llm_provider: $('#cfg-llm').value,
        llm_base_url: $('#cfg-base').value.trim() || null,
        llm_model: $('#cfg-model').value.trim() || null,
        tts_provider: $('#cfg-tts').value
      };
      var key = $('#cfg-key').value.trim();
      if (key) body.llm_api_key = key;
      api('/api/config', { method: 'POST', body: body })
        .then(function () {
          showToast(lang === 'vi' ? 'Da ap dung cau hinh!' : 'Configuration applied!', 'success');
          $('#cfg-key').value = '';
        })
        .catch(function (e) { showToast(e.message, 'error'); });
    });
  }

  /* ---------- boot ---------- */

  document.addEventListener('DOMContentLoaded', function () {
    avatar = new window.AuraFx.HoloAvatar($('#stage-canvas'), $('#stage-portrait'));
    window.avatar = avatar;

    applyLang();
    $('#lang-btn').addEventListener('click', function () {
      lang = lang === 'en' ? 'vi' : 'en';
      localStorage.setItem('aura-lang', lang);
      applyLang();
      showView($('.nav-btn.active').dataset.view);
    });

    $$('.nav-btn').forEach(function (btn) {
      btn.addEventListener('click', function () { showView(btn.dataset.view); });
    });

    $('#persona-select').addEventListener('change', function (e) {
      state.personaId = e.target.value;
      localStorage.setItem('aura-persona', state.personaId);
      var text = e.target.options[e.target.selectedIndex].textContent;
      showToast((lang === 'vi' ? 'Da chuyen model: ' : 'Switched model: ') + text, 'success');
    });

    bindChat();
    bindStudio();
    bindMemory();
    bindSettings();
    loadPersonas();
    loadCrew();
    connectWS();
  });
})();
