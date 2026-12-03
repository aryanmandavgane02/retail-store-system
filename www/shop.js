/* Customer storefront: catalogue, cart, checkout, payment, order tracking, account. */
'use strict';

const app = document.getElementById('app');
let me = null;                 // logged-in user or null
let filters = { q: '', category: '', sort: 'name' };

/* ---------------- cart (kept in the browser until checkout) ---------------- */
const Cart = {
  load() { try { return JSON.parse(localStorage.getItem('rs_cart')) || {}; } catch { return {}; } },
  save(c) { localStorage.setItem('rs_cart', JSON.stringify(c)); renderCartCount(); },
  add(id, qty = 1) { const c = this.load(); c[id] = Math.min(100, (c[id] || 0) + qty); this.save(c); },
  set(id, qty) { const c = this.load(); if (qty > 0) c[id] = Math.min(100, qty); else delete c[id]; this.save(c); },
  clear() { this.save({}); },
  count() { return Object.values(this.load()).reduce((a, b) => a + b, 0); },
};
function renderCartCount() { document.getElementById('cart-count').textContent = Cart.count(); }

/* ---------------- header ---------------- */
function renderNav() {
  const el = document.getElementById('nav-user');
  if (me) {
    el.innerHTML = `
      <a href="#/orders">My orders</a>
      <a href="#/account">${esc(me.name.split(' ')[0])}</a>
      ${me.role === 'admin' ? '<a href="admin.html">Admin</a>' : ''}
      <button class="linkbtn" data-action="logout">Log out</button>`;
  } else {
    el.innerHTML = '<a href="#/login">Log in</a><a href="#/register">Sign up</a>';
  }
  const hash = location.hash || '#/';
  document.querySelectorAll('#nav a').forEach((a) => {
    const h = a.getAttribute('href');
    a.classList.toggle('active', h === hash || (h !== '#/' && hash.startsWith(h)));
  });
}

/* ---------------- views ---------------- */
async function viewCatalog() {
  app.innerHTML = '<p class="muted">Loading products…</p>';
  const [{ categories }, { products }] = await Promise.all([
    api('GET', '/categories'),
    api('GET', '/products', filters),
  ]);
  const chips = [{ category: '', products: null }, ...categories].map((c) => `
    <button class="chip ${filters.category === c.category ? 'active' : ''}" data-action="category"
      data-category="${esc(c.category)}">${c.category ? esc(c.category) : 'All'}</button>`).join('');

  app.innerHTML = `
    <div class="row">
      <h1>${filters.q ? `Results for “${esc(filters.q)}”` : 'Shop'}</h1>
      <span class="spacer"></span>
      <label class="small muted" for="sort">Sort</label>
      <select id="sort" class="small" data-action="sort" aria-label="Sort products">
        <option value="name">Name</option>
        <option value="price_asc">Price: low to high</option>
        <option value="price_desc">Price: high to low</option>
        <option value="newest">Newest</option>
      </select>
    </div>
    <div class="chips">${chips}</div>
    ${products.length ? `<div class="products">${products.map(productCard).join('')}</div>`
                      : '<div class="card empty">No products match your search.</div>'}`;
  document.getElementById('sort').value = filters.sort;
  applyStyles(app);
}

function productCard(p) {
  const t = thumb(p);
  const stock = p.stock <= 0 ? '<span class="pill bad">Out of stock</span>'
    : p.stock <= 5 ? `<span class="pill warn">Only ${p.stock} left</span>`
    : '<span class="pill ok">In stock</span>';
  return `
    <article class="card product">
      <div class="thumb" data-bg="${t.color}">${esc(t.initials)}</div>
      <div class="row"><span class="small muted">${esc(p.category)}</span><span class="spacer"></span>${stock}</div>
      <div class="name">${esc(p.name)}</div>
      <div class="desc">${esc(p.description || '')}</div>
      <div class="row">
        <span class="price">${money(p.price_cents)}</span><span class="spacer"></span>
        <button class="btn primary small" data-action="add" data-id="${p.id}" ${p.stock <= 0 ? 'disabled' : ''}>
          Add to cart</button>
      </div>
    </article>`;
}

async function viewCart() {
  const cart = Cart.load();
  const ids = Object.keys(cart);
  if (!ids.length) {
    app.innerHTML = '<div class="card empty"><h2>Your cart is empty</h2><a class="btn primary" href="#/">Browse products</a></div>';
    return;
  }
  const { products } = await api('GET', '/products');
  const byId = Object.fromEntries(products.map((p) => [String(p.id), p]));
  let total = 0;
  const rows = ids.map((id) => {
    const p = byId[id];
    if (!p) return `<tr><td colspan="4" class="muted">An item is no longer sold and was removed.</td></tr>`;
    const qty = cart[id];
    total += p.price_cents * qty;
    const warn = qty > p.stock ? `<span class="pill bad">Only ${p.stock} available</span>` : '';
    return `<tr>
      <td><strong>${esc(p.name)}</strong><div class="small muted">${esc(p.sku)} · ${money(p.price_cents)} each</div>${warn}</td>
      <td><span class="qty">
        <button class="btn small" data-action="qty" data-id="${id}" data-delta="-1" aria-label="Decrease">−</button>
        <input type="number" min="0" max="100" value="${qty}" data-action="qty-input" data-id="${id}" aria-label="Quantity">
        <button class="btn small" data-action="qty" data-id="${id}" data-delta="1" aria-label="Increase">+</button>
      </span></td>
      <td class="num">${money(p.price_cents * qty)}</td>
      <td><button class="btn small danger" data-action="remove" data-id="${id}">Remove</button></td></tr>`;
  });
  ids.filter((id) => !byId[id]).forEach((id) => Cart.set(id, 0));

  app.innerHTML = `
    <div class="two-col">
      <section class="card">
        <h1>Cart</h1>
        <div class="table-wrap"><table>
          <thead><tr><th>Item</th><th>Qty</th><th class="num">Subtotal</th><th></th></tr></thead>
          <tbody>${rows.join('')}</tbody>
        </table></div>
      </section>
      <aside class="card">
        <h2>Checkout</h2>
        ${me ? `
          <form id="checkout-form">
            <label for="address">Shipping address</label>
            <textarea id="address" name="address" required minlength="10" maxlength="500">${esc(me.address || '')}</textarea>
            <div class="total-line"><span>Total</span><span>${money(total)}</span></div>
            <p class="small muted">Stock is reserved when you place the order. Pay within 30 minutes or the order is released.</p>
            <button class="btn primary block" type="submit">Place order</button>
          </form>`
        : `<div class="total-line"><span>Total</span><span>${money(total)}</span></div>
           <p class="muted">Log in to check out.</p>
           <a class="btn primary block" href="#/login?next=cart">Log in</a>`}
      </aside>
    </div>`;
}

function payForm(order) {
  return `
    <div class="row"><h2>Pay for order #${order.id}</h2><span class="spacer"></span>
      <button class="btn small" data-close>✕</button></div>
    <p>Amount due: <strong>${money(order.total_cents)}</strong></p>
    <div class="tabs" role="tablist">
      <button class="active" data-action="pay-tab" data-tab="CARD" type="button">Card</button>
      <button data-action="pay-tab" data-tab="UPI" type="button">UPI</button>
    </div>
    <form id="pay-form" data-order="${order.id}">
      <input type="hidden" name="method" value="CARD">
      <div data-tab-panel="CARD">
        <label for="card_holder">Name on card</label>
        <input id="card_holder" name="card_holder" autocomplete="cc-name" value="${esc(me?.name || '')}">
        <label for="card_number">Card number</label>
        <input id="card_number" name="card_number" inputmode="numeric" autocomplete="cc-number" placeholder="4111 1111 1111 1111">
        <div class="grid2">
          <div><label for="exp">Expiry (MM/YY)</label><input id="exp" name="exp" placeholder="12/29" autocomplete="cc-exp"></div>
          <div><label for="cvv">CVV</label><input id="cvv" name="cvv" inputmode="numeric" maxlength="4" autocomplete="cc-csc"></div>
        </div>
      </div>
      <div data-tab-panel="UPI" class="hidden">
        <label for="upi_id">UPI ID</label>
        <input id="upi_id" name="upi_id" placeholder="name@bank">
      </div>
      <p class="hint">Demo gateway, no real money moves. Approved: 4111 1111 1111 1111 or any <em>name@bank</em>.
        Declined: 4000 0000 0000 0002 or <em>fail@upi</em>. Card details are never stored; only the last 4 digits.</p>
      <button class="btn primary block" type="submit">Pay ${money(order.total_cents)}</button>
    </form>`;
}

const FLOW = ['PENDING_PAYMENT', 'PAID', 'PROCESSING', 'SHIPPED', 'DELIVERED'];

function orderProgress(status) {
  if (status === 'CANCELLED') return '<div class="progress"><div class="cancel"></div></div>';
  const idx = FLOW.indexOf(status);
  return `<div class="progress">${FLOW.slice(1).map((_, i) => `<div class="${i < idx ? 'done' : ''}"></div>`).join('')}</div>
    <div class="row small muted"><span>Paid</span><span class="spacer"></span><span>Processing</span>
    <span class="spacer"></span><span>Shipped</span><span class="spacer"></span><span>Delivered</span></div>`;
}

async function viewOrders() {
  if (!me) return go('#/login?next=orders');
  const { orders } = await api('GET', '/orders');
  app.innerHTML = `
    <h1>My orders</h1>
    ${orders.length ? `<div class="card table-wrap"><table>
      <thead><tr><th>Order</th><th>Placed</th><th>Items</th><th>Status</th><th class="num">Total</th></tr></thead>
      <tbody>${orders.map((o) => `
        <tr class="clickable" data-href="#/orders/${o.id}">
          <td><a href="#/orders/${o.id}">#${o.id}</a></td><td>${fmtDate(o.created_at)}</td>
          <td>${o.items}</td><td>${statusPill(o.status)}</td><td class="num">${money(o.total_cents)}</td>
        </tr>`).join('')}</tbody></table></div>`
      : '<div class="card empty">You have not placed any orders yet.</div>'}`;
}

async function viewOrder(id) {
  if (!me) return go('#/login');
  const { order, items, events, payments } = await api('GET', `/orders/${id}`);
  const canPay = order.status === 'PENDING_PAYMENT';
  const canCancel = order.status === 'PENDING_PAYMENT' || order.status === 'PAID';
  app.innerHTML = `
    <p><a href="#/orders">← All orders</a></p>
    <div class="two-col">
      <section class="card stack">
        <div class="row"><h1>Order #${order.id}</h1>${statusPill(order.status)}</div>
        ${orderProgress(order.status)}
        <div class="table-wrap"><table>
          <thead><tr><th>Item</th><th class="num">Qty</th><th class="num">Price</th><th class="num">Subtotal</th></tr></thead>
          <tbody>${items.map((i) => `<tr><td>${esc(i.product_name)}</td><td class="num">${i.qty}</td>
            <td class="num">${money(i.unit_price_cents)}</td><td class="num">${money(i.line_total_cents)}</td></tr>`).join('')}
          </tbody></table></div>
        <div class="total-line"><span>Total</span><span>${money(order.total_cents)}</span></div>
        <div><h3>Ship to</h3><p class="muted">${esc(order.shipping_address)}</p>
          ${order.tracking_number ? `<p>Tracking number: <strong>${esc(order.tracking_number)}</strong></p>` : ''}</div>
        <div class="row">
          ${canPay ? '<button class="btn primary" data-action="pay">Pay now</button>' : ''}
          ${canCancel ? '<button class="btn danger" data-action="cancel-order">Cancel order</button>' : ''}
        </div>
      </section>
      <aside class="card stack">
        <div><h2>Tracking</h2><ul class="timeline">${events.map((e) => `
          <li><strong>${esc(e.status.replace('_', ' '))}</strong><div class="small">${esc(e.note || '')}</div>
          <div class="small muted">${fmtDate(e.created_at)}</div></li>`).join('')}</ul></div>
        ${payments.length ? `<div><h2>Payments</h2>${payments.map((p) => `
          <div class="small" ><div class="row">${statusPill(p.status)}<span>${money(p.amount_cents)}</span></div>
          <div class="muted">${esc(p.method)} ${p.card_brand ? esc(p.card_brand) + ' •••• ' + esc(p.card_last4) : esc(p.upi_id || '')}
          · ${esc(p.txn_ref)}</div><div class="muted">${esc(p.message || '')}</div></div>`).join('<hr>')}</div>` : ''}
      </aside>
    </div>`;
  app.dataset.order = JSON.stringify(order);
}

function viewLogin(register) {
  if (me) return go('#/');
  app.innerHTML = `
    <div class="card narrow">
      <h1>${register ? 'Create your account' : 'Log in'}</h1>
      <form id="${register ? 'register' : 'login'}-form">
        ${register ? `<label for="name">Full name</label><input id="name" name="name" required minlength="2" autocomplete="name">` : ''}
        <label for="email">Email</label>
        <input id="email" name="email" type="email" required autocomplete="email">
        <label for="password">Password</label>
        <input id="password" name="password" type="password" required autocomplete="${register ? 'new-password' : 'current-password'}">
        ${register ? `<p class="small muted">At least 8 characters, with a letter and a digit.</p>
          <label for="phone">Phone (optional)</label><input id="phone" name="phone" autocomplete="tel">
          <label for="address">Address (optional, used for delivery)</label>
          <textarea id="address" name="address" autocomplete="street-address"></textarea>` : ''}
        <p></p>
        <button class="btn primary block" type="submit">${register ? 'Create account' : 'Log in'}</button>
      </form>
      <p class="small muted">${register ? 'Already have an account? <a href="#/login">Log in</a>'
                                        : 'New here? <a href="#/register">Create an account</a>'}</p>
    </div>`;
}

function viewAccount() {
  if (!me) return go('#/login');
  app.innerHTML = `
    <div class="two-col">
      <section class="card">
        <h1>My account</h1>
        <form id="account-form">
          <label for="name">Full name</label><input id="name" name="name" value="${esc(me.name)}" required>
          <label>Email</label><input value="${esc(me.email)}" disabled>
          <label for="phone">Phone</label><input id="phone" name="phone" value="${esc(me.phone || '')}">
          <label for="address">Default shipping address</label>
          <textarea id="address" name="address">${esc(me.address || '')}</textarea>
          <p></p><button class="btn primary" type="submit">Save changes</button>
        </form>
      </section>
      <aside class="card">
        <h2>Change password</h2>
        <form id="password-form">
          <label for="current_password">Current password</label>
          <input id="current_password" name="current_password" type="password" required autocomplete="current-password">
          <label for="new_password">New password</label>
          <input id="new_password" name="new_password" type="password" required autocomplete="new-password">
          <p></p><button class="btn" type="submit">Update password</button>
        </form>
        <p class="small muted">Changing your password signs you out on all other devices.</p>
      </aside>
    </div>`;
}

/* ---------------- router ---------------- */
function go(hash) { location.hash = hash; }

async function route() {
  const hash = location.hash || '#/';
  const [path] = hash.slice(1).split('?');
  renderNav();
  try {
    if (path === '/' || path === '') await viewCatalog();
    else if (path === '/cart') await viewCart();
    else if (path === '/orders') await viewOrders();
    else if (/^\/orders\/\d+$/.test(path)) await viewOrder(path.split('/')[2]);
    else if (path === '/login') viewLogin(false);
    else if (path === '/register') viewLogin(true);
    else if (path === '/account') viewAccount();
    else app.innerHTML = '<div class="card empty">Page not found. <a href="#/">Back to the shop</a></div>';
  } catch (e) {
    if (e.status === 401) { me = null; renderNav(); return go('#/login'); }
    app.innerHTML = `<div class="card empty">${esc(e.message)}</div>`;
  }
  window.scrollTo(0, 0);
}

function nextAfterLogin() {
  const m = /next=(\w+)/.exec(location.hash);
  go(m ? `#/${m[1]}` : '#/');
}

/* ---------------- events (delegated: CSP forbids inline handlers) ---------------- */
document.addEventListener('click', async (e) => {
  const row = e.target.closest('tr[data-href]');
  if (row && !e.target.closest('a,button')) return go(row.dataset.href);
  const el = e.target.closest('[data-action]');
  if (!el || el.tagName === 'SELECT' || el.tagName === 'INPUT') return;
  const a = el.dataset.action;
  try {
    if (a === 'add') { Cart.add(el.dataset.id); toast('Added to cart'); }
    else if (a === 'category') { filters.category = el.dataset.category; await viewCatalog(); }
    else if (a === 'qty') {
      const c = Cart.load();
      Cart.set(el.dataset.id, (c[el.dataset.id] || 0) + Number(el.dataset.delta));
      await viewCart();
    } else if (a === 'remove') { Cart.set(el.dataset.id, 0); await viewCart(); }
    else if (a === 'logout') {
      await api('POST', '/auth/logout');
      me = null; toast('Logged out'); go('#/'); renderNav();
    } else if (a === 'pay') {
      openModal(payForm(JSON.parse(app.dataset.order)));
    } else if (a === 'pay-tab') {
      const modal = el.closest('.modal');
      modal.querySelectorAll('.tabs button').forEach((b) => b.classList.toggle('active', b === el));
      modal.querySelectorAll('[data-tab-panel]').forEach((p) =>
        p.classList.toggle('hidden', p.dataset.tabPanel !== el.dataset.tab));
      modal.querySelector('input[name=method]').value = el.dataset.tab;
    } else if (a === 'cancel-order') {
      const order = JSON.parse(app.dataset.order);
      if (!confirm(`Cancel order #${order.id}?${order.status === 'PAID' ? ' Your payment will be refunded.' : ''}`)) return;
      await api('POST', `/orders/${order.id}/cancel`);
      toast('Order cancelled');
      await viewOrder(order.id);
    }
  } catch (err) { toast(err.message, true); }
});

document.addEventListener('change', async (e) => {
  const el = e.target;
  if (el.dataset.action === 'sort') { filters.sort = el.value; await viewCatalog(); }
  if (el.dataset.action === 'qty-input') { Cart.set(el.dataset.id, parseInt(el.value, 10) || 0); await viewCart(); }
});

document.addEventListener('submit', async (e) => {
  const f = e.target;
  e.preventDefault();
  try {
    await busy(f, async () => {
      if (f.id === 'search-form') {
        filters.q = document.getElementById('search').value.trim();
        if (location.hash !== '#/' && location.hash !== '') go('#/'); else await viewCatalog();
      } else if (f.id === 'login-form') {
        ({ user: me } = await api('POST', '/auth/login', formData(f)));
        toast(`Welcome back, ${me.name}`);
        nextAfterLogin();
      } else if (f.id === 'register-form') {
        ({ user: me } = await api('POST', '/auth/register', formData(f)));
        toast('Account created');
        nextAfterLogin();
      } else if (f.id === 'checkout-form') {
        const items = Object.entries(Cart.load()).map(([id, q]) => `${id}:${q}`).join(',');
        const { order } = await api('POST', '/orders', { items, address: formData(f).address });
        Cart.clear();
        go(`#/orders/${order.id}`);
        setTimeout(() => openModal(payForm(order)), 300);
      } else if (f.id === 'pay-form') {
        const d = formData(f);
        const [mm, yy] = (d.exp || '').split('/').map((s) => s.trim());
        await api('POST', `/orders/${f.dataset.order}/pay`, {
          method: d.method, card_holder: d.card_holder, card_number: d.card_number,
          exp_month: mm, exp_year: yy, cvv: d.cvv, upi_id: d.upi_id,
        });
        closeModal();
        toast('Payment successful, thank you!');
        await viewOrder(f.dataset.order);
      } else if (f.id === 'account-form') {
        ({ user: me } = await api('PUT', '/account', formData(f)));
        toast('Profile saved');
        renderNav();
      } else if (f.id === 'password-form') {
        await api('PUT', '/account/password', formData(f));
        f.reset();
        toast('Password changed');
      }
    });
  } catch (err) {
    toast(err.message, true);
    if (f.id === 'pay-form' && err.status === 402) await viewOrder(f.dataset.order).catch(() => {});
  }
});

window.addEventListener('hashchange', route);

(async function init() {
  renderCartCount();
  try { ({ user: me } = await api('GET', '/auth/me')); } catch { me = null; }
  route();
})();
