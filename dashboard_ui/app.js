'use strict';

const el = id => document.getElementById(id);
const number = new Intl.NumberFormat('ru-RU', {maximumFractionDigits: 2});
const clock = new Intl.DateTimeFormat('ru-RU', {hour: '2-digit', minute: '2-digit', second: '2-digit'});
const history = [];
let token = '';
let refreshing = false;
let lastSample = null;
let lastPrivate = false;
let lastState;

const unit = (value, suffix = '') => value == null ? '—' : number.format(value) + suffix;
function duration(value) {
  const minutes = Math.floor(value / 60);
  const hours = Math.floor(minutes / 60);
  if (hours) return hours + ' ч ' + minutes % 60 + ' мин';
  return minutes ? minutes + ' мин ' + value % 60 + ' с' : value + ' с';
}
function element(tag, value, className) {
  const node = document.createElement(tag);
  if (value !== undefined) node.textContent = value;
  if (className) node.className = className;
  return node;
}
async function api(path, key = '', command) {
  const headers = key ? {Authorization: 'Bearer ' + key} : {};
  const options = {headers, cache: 'no-store'};
  if (command !== undefined) {
    options.method = 'POST';
    headers['Content-Type'] = 'application/json';
    options.body = JSON.stringify({command});
  }
  const response = await fetch(path, options);
  const body = await response.json();
  if (!response.ok) {
    const error = new Error(body.error || 'Сервер недоступен');
    error.status = response.status;
    throw error;
  }
  return body;
}

function plot() {
  const canvas = el('chart');
  const {clientWidth: width, clientHeight: height} = canvas;
  if (!width || !height) return;
  const ratio = Math.min(devicePixelRatio || 1, 2);
  canvas.width = Math.round(width * ratio);
  canvas.height = Math.round(height * ratio);
  const ctx = canvas.getContext('2d');
  ctx.scale(ratio, ratio);
  const left = 23, right = width - 26, top = 14, bottom = height - 15;
  const dy = bottom - top;
  const msMax = Math.max(10, Math.ceil(Math.max(0, ...history.map(p => p.avgMs)) / 10) * 10);
  ctx.font = '11px system-ui';
  for (let i = 0; i <= 4; i++) {
    const y = top + i * dy / 4;
    ctx.strokeStyle = '#2b3530';
    ctx.beginPath(); ctx.moveTo(left, y); ctx.lineTo(right, y); ctx.stroke();
    ctx.fillStyle = '#9caea3';
    ctx.textAlign = 'right';
    ctx.fillText(String(20 - i * 5), left - 5, y + 4);
    ctx.textAlign = 'left';
    ctx.fillText(number.format(msMax * (4 - i) / 4), right + 5, y + 4);
  }
  if (!history.length) {
    ctx.fillStyle = '#9caea3'; ctx.textAlign = 'center';
    ctx.fillText('Ожидание первого замера', width / 2, height / 2);
    return;
  }
  const x = i => history.length === 1 ? left + (right - left) / 2 : left + i * (right - left) / (history.length - 1);
  for (const [key, max, color] of [['tps', 20, '#a8d798'], ['avgMs', msMax, '#8bbfdd']]) {
    ctx.beginPath();
    ctx.strokeStyle = color;
    ctx.fillStyle = color;
    ctx.lineWidth = 2;
    for (const [index, point] of history.entries()) {
      const y = bottom - Math.min(max, point[key]) * dy / max;
      if (history.length === 1) ctx.arc(x(index), y, 2.8, 0, Math.PI * 2);
      else if (index === 0) ctx.moveTo(x(index), y);
      else ctx.lineTo(x(index), y);
    }
    if (history.length === 1) ctx.fill();
    else ctx.stroke();
  }
}

function renderPlayers(state, privateView) {
  const columns = ['Ник', 'Пинг'];
  if (privateView) columns.push('В игре', 'HP', state.mode === 'PvP' ? 'Убийства' : 'Голод', 'Координаты', 'Роль', 'Действия');
  el('player-columns').replaceChildren(...columns.map(value => element('th', value)));
  const rows = state.players.map(player => {
    const row = element('tr');
    row.append(element('td', player.name), element('td', unit(player.ping, ' мс')));
    if (privateView) {
      for (const value of [duration(player.onlineFor), unit(player.health) + '/20', state.mode === 'PvP' ? player.kills : player.food + '/20',
        [player.x, player.y, player.z].join(' / ')]) row.append(element('td', value));
      row.append(element('td', player.op ? 'Админ' : 'Игрок', player.op ? 'role' : ''));
      const actions = element('td');
      for (const [label, command] of [[player.op ? 'Снять права' : 'Выдать права', player.op ? 'deop' : 'op'], ['Кик', 'kick']]) {
        const button = element('button', label);
        button.type = 'button';
        button.setAttribute('aria-label', label + ' · ' + player.name);
        button.addEventListener('click', () => execute(command + ' #' + player.id, button));
        actions.append(button);
      }
      row.append(actions);
    }
    return row;
  });
  if (!rows.length) {
    const row = element('tr'), empty = element('td', 'Сейчас никто не играет', 'muted');
    empty.colSpan = columns.length;
    row.append(empty);
    rows.push(row);
  }
  el('player-list').replaceChildren(...rows);
  el('player-count').textContent = state.online + ' / ' + state.slots;
}
function renderFeed(name, entries) {
  const list = el(name);
  const signature = JSON.stringify(entries);
  if (list.dataset.signature === signature) return;
  list.dataset.signature = signature;
  const follow = list.scrollHeight - list.scrollTop <= list.clientHeight + 30;
  const rows = entries.map(entry => {
    const row = element('li');
    row.append(element('time', clock.format(entry.at * 1000)));
    if (entry.author) row.append(element('strong', entry.author));
    row.append(document.createTextNode(entry.text));
    return row;
  });
  if (!rows.length) rows.push(element('li', 'Пока пусто', 'muted'));
  list.replaceChildren(...rows);
  if (follow) list.scrollTop = list.scrollHeight;
}

function render(state, privateView) {
  lastState = state;
  lastPrivate = privateView;
  el('connection').className = 'connection online';
  el('connection').textContent = 'Сервер в сети';
  el('version').textContent = 'Java ' + state.version;
  el('mode').textContent = state.mode;
  el('uptime').textContent = 'Время работы · ' + duration(state.uptime);
  el('online').textContent = state.online + ' / ' + state.slots;
  el('distance').textContent = 'Дальность · ' + state.viewDistance + ' чанков';
  el('anti').textContent = state.anticheat ? 'Включён' : 'Выключен';
  const m = state.metrics;
  el('tps').textContent = unit(m?.tps);
  el('ram').textContent = unit(m?.rssMiB, ' МиБ');
  el('cpu').textContent = unit(m?.cpu, '%');
  const peak = 'Пик ' + unit(m?.peakMiB, ' МиБ');
  el('memory-detail').textContent = state.memoryLimitMiB ? peak + ' · лимит ' + unit(state.memoryLimitMiB, ' МиБ') : peak;
  el('tick-avg').textContent = unit(m?.avgMs, ' мс');
  el('tick-max').textContent = unit(m?.maxMs, ' мс');
  el('network-in').textContent = unit(m?.rx, ' КиБ/с');
  el('network-out').textContent = unit(m?.tx, ' КиБ/с');
  if (m && lastSample !== state.sample) {
    lastSample = state.sample;
    history.push(m);
    if (history.length > 60) history.shift();
    el('graph-period').textContent = history.length + ' зам. · обновление метрик каждые 5 с';
  }
  plot();
  renderPlayers(state, privateView);
  if (privateView) {
    renderFeed('chat-log', state.chat);
    renderFeed('console-log', state.logs);
  }
}
function adminVisibility(active) {
  el('sign-in').hidden = active;
  el('admin-content').hidden = !active;
  el('sign-out').hidden = !active;
  el('admin-state').textContent = active ? 'Доступ администратора активен' : 'Вход для просмотра чата и доступа к консоли';
  if (!active) {
    for (const id of ['chat-log', 'console-log']) {
      el(id).replaceChildren();
      delete el(id).dataset.signature;
    }
    for (const id of ['command-result', 'command', 'chat-message']) el(id).value = '';
  }
}
function signOut() {
  token = '';
  adminVisibility(false);
  if (lastState && lastPrivate) {
    lastState = undefined;
    el('player-list').replaceChildren();
    el('player-columns').replaceChildren();
  }
  refresh();
}
async function execute(command, button) {
  if (!token || !command.trim()) return false;
  button.disabled = true;
  const key = token;
  try {
    const reply = await api('/api/command', key, command);
    if (token !== key) return false;
    el('command-result').value = reply.result;
    await refresh();
    return true;
  } catch (error) {
    if (token === key) el('command-result').value = error.message;
    return false;
  } finally {
    button.disabled = false;
  }
}
async function refresh() {
  if (refreshing) return;
  refreshing = true;
  const key = token;
  try {
    const state = await api(key ? '/api/admin' : '/api/status', key);
    if (token === key) render(state, Boolean(key));
  } catch (error) {
    if (token !== key) return;
    if (key && (error.status === 401 || error.status === 403)) {
      signOut();
      el('login-result').value = error.message;
    } else {
      el('connection').className = 'connection offline';
      el('connection').textContent = 'Нет связи с сервером';
    }
  } finally {
    refreshing = false;
  }
}
el('sign-in').addEventListener('submit', async event => {
  event.preventDefault();
  const button = event.submitter;
  button.disabled = true;
  const key = el('token').value.trim();
  try {
    const state = await api('/api/admin', key);
    token = key;
    el('token').value = '';
    el('login-result').value = '';
    adminVisibility(true);
    render(state, true);
  } catch (error) {
    el('login-result').value = error.message;
  } finally {
    button.disabled = false;
  }
});
el('sign-out').addEventListener('click', signOut);
el('help').addEventListener('click', event => execute('help', event.currentTarget));
el('command-form').addEventListener('submit', async event => {
  event.preventDefault();
  if (await execute(el('command').value, event.submitter)) el('command').value = '';
});
el('chat-form').addEventListener('submit', async event => {
  event.preventDefault();
  if (await execute('say ' + el('chat-message').value, event.submitter)) el('chat-message').value = '';
});
window.addEventListener('resize', plot);
refresh();
setInterval(refresh, 3000);
