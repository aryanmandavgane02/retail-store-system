/* Shared helpers for the shop and admin pages. */
'use strict';

const API_BASE = '/api';

/* Calls the C API. Bodies are form-encoded; the X-Requested-With header is the
 * anti-CSRF token the server requires on every state-changing request. */
async function api(method, path, data) {
  const opts = { method, credentials: 'same-origin', headers: { 'X-Requested-With': 'RetailStore' } };
  let url = API_BASE + path;
  if (data) {
    const body = new URLSearchParams();
    for (const [k, v] of Object.entries(data)) if (v !== undefined && v !== null) body.append(k, v);
    if (method === 'GET') url += (url.includes('?') ? '&' : '?') + body.toString();
    else {
      opts.body = body.toString();
      opts.headers['Content-Type'] = 'application/x-www-form-urlencoded';
    }
  }
  let res;
  try {
    res = await fetch(url, opts);
  } catch (e) {
    throw new ApiError(0, 'Cannot reach the server');
  }
  const json = await res.json().catch(() => ({}));
  if (!res.ok) throw new ApiError(res.status, json.error || `Request failed (${res.status})`);
  return json;
}

class ApiError extends Error {
  constructor(status, message) { super(message); this.status = status; }
}

const money = (paise) => '₹' + (Number(paise || 0) / 100).toLocaleString('en-IN', {
  minimumFractionDigits: 2, maximumFractionDigits: 2,
});

/* Escapes text for safe insertion into innerHTML. */
function esc(s) {
  return String(s ?? '').replace(/[&<>"']/g, (c) => ({
    '&': '&amp;', '<': '&lt;', '>': '&gt;', '"': '&quot;', "'": '&#39;',
  }[c]));
}

function fmtDate(s) {
  if (!s) return '—';
  const d = new Date(s.replace(' ', 'T'));
  return isNaN(d) ? s : d.toLocaleString('en-IN', { dateStyle: 'medium', timeStyle: 'short' });
}

const STATUS_CLASS = {
  PENDING_PAYMENT: 'warn', PAID: 'info', PROCESSING: 'info', SHIPPED: 'info',
  DELIVERED: 'ok', CANCELLED: 'bad', SUCCESS: 'ok', FAILED: 'bad', REFUNDED: 'warn',
};
const statusPill = (s) =>
  `<span class="pill ${STATUS_CLASS[s] || ''}">${esc(String(s).replace('_', ' '))}</span>`;

let toastTimer;
function toast(msg, isError = false) {
  let el = document.getElementById('toast');
  if (!el) {
    el = document.createElement('div');
    el.id = 'toast';
    document.body.appendChild(el);
  }
  el.textContent = msg;
  el.className = isError ? 'error' : '';
  el.classList.remove('hidden');
  clearTimeout(toastTimer);
  toastTimer = setTimeout(() => el.classList.add('hidden'), 3500);
}

/* Collects a form's named fields into a plain object. */
const formData = (form) => Object.fromEntries(new FormData(form).entries());

/* Opens a modal; returns the modal element. Clicking the backdrop or [data-close] closes it. */
function openModal(html) {
  closeModal();
  const back = document.createElement('div');
  back.className = 'modal-back';
  back.id = 'modal';
  back.innerHTML = `<div class="modal card">${html}</div>`;
  back.addEventListener('click', (e) => {
    if (e.target === back || e.target.closest('[data-close]')) closeModal();
  });
  document.body.appendChild(back);
  const first = back.querySelector('input, select, textarea');
  if (first) first.focus();
  return back.querySelector('.modal');
}
function closeModal() {
  document.getElementById('modal')?.remove();
}
document.addEventListener('keydown', (e) => { if (e.key === 'Escape') closeModal(); });

/* Coloured placeholder "image" for a product, derived from its category. */
const CAT_COLORS = ['#1f5eff', '#12805c', '#b54708', '#7a5af8', '#c0362c', '#0e7490', '#475467'];
function thumb(p) {
  let h = 0;
  for (const c of p.category || '') h = (h * 31 + c.charCodeAt(0)) >>> 0;
  const initials = (p.name || '?').split(/\s+/).slice(0, 2).map((w) => w[0]).join('').toUpperCase();
  return { color: CAT_COLORS[h % CAT_COLORS.length], initials };
}

/* The Content-Security-Policy forbids inline style="" attributes, so dynamic colours and
 * sizes are written as data-* attributes and applied through the CSSOM here. */
function applyStyles(root = document) {
  root.querySelectorAll('[data-bg]').forEach((el) => { el.style.background = el.dataset.bg; });
  root.querySelectorAll('[data-w]').forEach((el) => { el.style.width = el.dataset.w + '%'; });
  root.querySelectorAll('[data-h]').forEach((el) => { el.style.height = el.dataset.h + '%'; });
}

/* Disables a form's submit button while an async action runs. */
async function busy(form, fn) {
  const btn = form.querySelector('[type=submit]');
  if (btn) btn.disabled = true;
  try { return await fn(); } finally { if (btn) btn.disabled = false; }
}
