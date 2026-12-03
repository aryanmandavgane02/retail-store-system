/* Admin console: dashboard, inventory, orders, customers, reports. */
'use strict';

const app = document.getElementById('app');
let me = null;
let orderFilter = { status: '', q: '' };
let productFilter = { q: '', low: 0 };
let cache = {};          // last-loaded rows, keyed by view, for edit dialogs

const NEXT = { PAID: 'PROCESSING', PROCESSING: 'SHIPPED', SHIPPED: 'DELIVERED' };
const NEXT_LABEL = { PROCESSING: 'Start processing', SHIPPED: 'Mark shipped', DELIVERED: 'Mark delivered' };

/* ---------------- dashboard ---------------- */
async function viewDashboard() {
  const [{ summary: s, by_status }, { sales }, { products: top }, { alerts }] = await Promise.all([
    api('GET', '/reports/summary'),
    api('GET', '/reports/sales', { days: 30 }),
    api('GET', '/reports/top-products', { days: 30, limit: 5 }),
    api('GET', '/reports/alerts'),
  ]);

  // Fill every day of the last 30 so gaps show as empty bars.
  const byDay = Object.fromEntries(sales.map((d) => [d.day, d]));
  const days = [];
  for (let i = 29; i >= 0; i--) {
    const d = new Date(); d.setDate(d.getDate() - i);
    const key = d.toLocaleDateString('en-CA');      // YYYY-MM-DD in local time
    days.push({ day: key, revenue: Number(byDay[key]?.revenue_cents || 0), orders: byDay[key]?.orders || 0 });
  }
  const max = Math.max(1, ...days.map((d) => d.revenue));
  const topMax = Math.max(1, ...top.map((p) => Number(p.revenue_cents)));

  const kpi = (label, value, cls = '') => `<div class="card kpi ${cls}"><div class="label">${label}</div><div class="value num">${value}</div></div>`;
  app.innerHTML = `
    <h1>Dashboard</h1>
    <div class="kpis">
      ${kpi('Revenue today', money(s.revenue_today_cents))}
      ${kpi('Revenue (30 days)', money(s.revenue_30d_cents))}
      ${kpi('Revenue (all time)', money(s.revenue_cents))}
      ${kpi('Orders to fulfil', s.orders_to_fulfil, s.orders_to_fulfil ? 'alert' : '')}
      ${kpi('Customers', s.customers)}
      ${kpi('Stock value', money(s.stock_value_cents))}
      ${kpi('Low-stock products', s.low_stock_products, s.low_stock_products ? 'alert' : '')}
      ${kpi('Out of stock', s.out_of_stock, s.out_of_stock ? 'alert' : '')}
    </div>
    <p></p>
    <div class="two-col">
      <section class="card">
        <h2>Revenue, last 30 days</h2>
        <div class="bars" role="img" aria-label="Daily revenue bar chart">
          ${days.map((d) => `<div class="bar" data-h="${(d.revenue / max) * 100}"
              title="${d.day}: ${money(d.revenue)} from ${d.orders} order(s)"></div>`).join('')}
        </div>
        <div class="bar-axis"><span>${fmtDay(days[0].day)}</span><span>${fmtDay(days[29].day)}</span></div>
        <h2 class="mt">Top products (30 days)</h2>
        ${top.length ? top.map((p) => `<div class="hbar"><span>${esc(p.product_name)}</span>
            <div class="track"><div class="fill" data-w="${(Number(p.revenue_cents) / topMax) * 100}"></div></div>
            <span class="num small">${money(p.revenue_cents)} · ${p.units} sold</span></div>`).join('')
          : '<p class="muted">No paid orders yet.</p>'}
      </section>
      <aside class="stack">
        <div class="card">
          <h2>Orders by status</h2>
          <table><tbody>${by_status.map((r) => `<tr class="clickable" data-href="#/orders?status=${r.status}">
            <td>${statusPill(r.status)}</td><td class="num">${r.orders}</td></tr>`).join('')
            || '<tr><td class="muted">No orders yet</td></tr>'}</tbody></table>
        </div>
        <div class="card">
          <h2>Low-stock alerts</h2>
          <p class="small muted">Raised automatically by the retailstored daemon.</p>
          ${alerts.length ? `<table><tbody>${alerts.map((a) => `<tr>
              <td>${esc(a.name)}<div class="small muted">${esc(a.sku)} · since ${fmtDate(a.created_at)}</div></td>
              <td class="num"><span class="pill ${a.stock_now == 0 ? 'bad' : 'warn'}">${a.stock_now} left</span></td>
              <td><button class="btn small" data-action="stock" data-id="${a.product_id}" data-name="${esc(a.name)}">Restock</button></td>
            </tr>`).join('')}</tbody></table>` : '<p class="muted">No open alerts. 🎉</p>'}
        </div>
      </aside>
    </div>`;
  applyStyles(app);
}
const fmtDay = (d) => new Date(d + 'T00:00').toLocaleDateString('en-IN', { day: 'numeric', month: 'short' });

/* ---------------- products ---------------- */
async function viewProducts() {
  const { products } = await api('GET', '/products', { all: 1, sort: 'name', ...productFilter });
  cache.products = Object.fromEntries(products.map((p) => [p.id, p]));
  app.innerHTML = `
    <div class="row"><h1>Products &amp; stock</h1><span class="spacer"></span>
      <button class="btn primary" data-action="new-product">+ Add product</button></div>
    <form id="product-filter" class="row">
      <input name="q" placeholder="Search name, SKU, description" value="${esc(productFilter.q)}" class="search">
      <label class="row small"><input type="checkbox" name="low" value="1" ${productFilter.low ? 'checked' : ''}
        class="auto-width"> Low stock only</label>
      <button class="btn" type="submit">Filter</button>
    </form><p></p>
    <div class="card table-wrap"><table>
      <thead><tr><th>Product</th><th>Category</th><th class="num">Price</th><th class="num">Stock</th>
        <th class="num">Reorder at</th><th>Status</th><th></th></tr></thead>
      <tbody>${products.map((p) => `<tr>
        <td><strong>${esc(p.name)}</strong><div class="small muted">${esc(p.sku)}</div></td>
        <td>${esc(p.category)}</td>
        <td class="num">${money(p.price_cents)}</td>
        <td class="num"><span class="pill ${p.stock == 0 ? 'bad' : p.low_stock == 1 ? 'warn' : 'ok'}">${p.stock}</span></td>
        <td class="num">${p.reorder_level}</td>
        <td>${p.active == 1 ? '<span class="pill ok">Listed</span>' : '<span class="pill">Archived</span>'}</td>
        <td class="right"><div class="row">
          <button class="btn small" data-action="stock" data-id="${p.id}" data-name="${esc(p.name)}">Stock ±</button>
          <button class="btn small" data-action="edit-product" data-id="${p.id}">Edit</button>
          <button class="btn small" data-action="history" data-id="${p.id}" data-name="${esc(p.name)}">History</button>
          <button class="btn small danger" data-action="delete-product" data-id="${p.id}" data-name="${esc(p.name)}">Delete</button>
        </div></td></tr>`).join('') || '<tr><td colspan="7" class="empty">No products</td></tr>'}
      </tbody></table></div>`;
}

function productForm(p) {
  const isNew = !p;
  p = p || { sku: '', name: '', description: '', category: '', price_cents: '', stock: 0, reorder_level: 5, active: 1 };
  return `
    <div class="row"><h2>${isNew ? 'Add product' : 'Edit product'}</h2><span class="spacer"></span>
      <button class="btn small" data-close type="button">✕</button></div>
    <form id="product-form" data-id="${isNew ? '' : p.id}">
      <div class="grid2">
        <div><label for="sku">SKU</label><input id="sku" name="sku" value="${esc(p.sku)}" required maxlength="40"></div>
        <div><label for="category">Category</label><input id="category" name="category" value="${esc(p.category)}" required list="cats"></div>
      </div>
      <datalist id="cats">${[...new Set(Object.values(cache.products || {}).map((x) => x.category))]
        .map((c) => `<option value="${esc(c)}">`).join('')}</datalist>
      <label for="name">Name</label><input id="name" name="name" value="${esc(p.name)}" required maxlength="150">
      <label for="description">Description</label><textarea id="description" name="description">${esc(p.description || '')}</textarea>
      <div class="grid2">
        <div><label for="price">Price (₹)</label><input id="price" name="price" inputmode="decimal" required
          value="${p.price_cents === '' ? '' : (p.price_cents / 100).toFixed(2)}"></div>
        <div><label for="reorder_level">Low-stock alert at</label><input id="reorder_level" name="reorder_level" type="number" min="0" value="${p.reorder_level}"></div>
      </div>
      ${isNew ? `<label for="stock">Opening stock</label><input id="stock" name="stock" type="number" min="0" value="0">`
              : `<label for="active">Visibility</label><select id="active" name="active">
                   <option value="1" ${p.active == 1 ? 'selected' : ''}>Listed in shop</option>
                   <option value="0" ${p.active == 0 ? 'selected' : ''}>Archived (hidden)</option></select>
                 <p class="small muted">Stock is changed with "Stock ±" so every movement is logged.</p>`}
      <p></p><button class="btn primary block" type="submit">${isNew ? 'Create product' : 'Save changes'}</button>
    </form>`;
}

function stockForm(id, name) {
  return `
    <div class="row"><h2>Adjust stock</h2><span class="spacer"></span><button class="btn small" data-close type="button">✕</button></div>
    <p class="muted">${esc(name)}</p>
    <form id="stock-form" data-id="${id}">
      <label for="reason">Type</label>
      <select id="reason" name="reason">
        <option value="RESTOCK">Restock (goods received)</option>
        <option value="ADJUST">Correction (damage, loss, count fix)</option>
      </select>
      <label for="delta">Quantity change (use a minus sign to remove)</label>
      <input id="delta" name="delta" type="number" required placeholder="e.g. 25 or -2">
      <label for="note">Note</label><input id="note" name="note" maxlength="255" placeholder="Supplier invoice, reason…">
      <p></p><button class="btn primary block" type="submit">Apply</button>
    </form>`;
}

async function showHistory(id, name) {
  const { log } = await api('GET', '/reports/inventory-log', { product_id: id });
  openModal(`
    <div class="row"><h2>Stock history</h2><span class="spacer"></span><button class="btn small" data-close>✕</button></div>
    <p class="muted">${esc(name)}</p>
    <div class="table-wrap"><table><thead><tr><th>When</th><th>Type</th><th class="num">Change</th><th class="num">After</th><th>By / ref</th></tr></thead>
    <tbody>${log.map((l) => `<tr><td class="small">${fmtDate(l.created_at)}</td><td>${esc(l.reason)}</td>
      <td class="num">${l.delta > 0 ? '+' : ''}${l.delta}</td><td class="num">${l.stock_after}</td>
      <td class="small">${l.order_id ? `Order #${l.order_id}` : ''} ${esc(l.by_user || '')}<div class="muted">${esc(l.note || '')}</div></td></tr>`).join('')}
    </tbody></table></div>`);
}

/* ---------------- orders ---------------- */
async function viewOrders() {
  const { orders } = await api('GET', '/orders', orderFilter);
  const statuses = ['', 'PENDING_PAYMENT', 'PAID', 'PROCESSING', 'SHIPPED', 'DELIVERED', 'CANCELLED'];
  app.innerHTML = `
    <div class="row"><h1>Orders</h1><span class="spacer"></span>
      <a class="btn" href="${API_BASE}/reports/orders.csv?days=30">Export CSV (30 days)</a></div>
    <div class="chips">${statuses.map((s) => `<button class="chip ${orderFilter.status === s ? 'active' : ''}"
      data-action="order-status-filter" data-status="${s}">${s ? esc(s.replace('_', ' ')) : 'All'}</button>`).join('')}</div>
    <form id="order-filter" class="row"><input name="q" class="search" placeholder="Order #, customer name or email" value="${esc(orderFilter.q)}">
      <button class="btn" type="submit">Search</button></form><p></p>
    <div class="card table-wrap"><table>
      <thead><tr><th>Order</th><th>Customer</th><th>Placed</th><th class="num">Items</th><th class="num">Total</th><th>Status</th><th></th></tr></thead>
      <tbody>${orders.map((o) => `<tr class="clickable" data-action-row="order" data-id="${o.id}">
        <td>#${o.id}</td><td>${esc(o.customer_name)}<div class="small muted">${esc(o.customer_email)}</div></td>
        <td class="small">${fmtDate(o.created_at)}</td><td class="num">${o.items}</td>
        <td class="num">${money(o.total_cents)}</td><td>${statusPill(o.status)}</td>
        <td>${NEXT[o.status] ? `<button class="btn small primary" data-action="advance" data-id="${o.id}"
              data-next="${NEXT[o.status]}">${NEXT_LABEL[NEXT[o.status]]}</button>` : ''}</td></tr>`).join('')
        || '<tr><td colspan="7" class="empty">No orders match.</td></tr>'}</tbody></table></div>`;
}

async function showOrder(id) {
  const { order, items, events, payments } = await api('GET', `/orders/${id}`);
  const next = NEXT[order.status];
  const cancellable = ['PENDING_PAYMENT', 'PAID', 'PROCESSING'].includes(order.status);
  openModal(`
    <div class="row"><h2>Order #${order.id}</h2>${statusPill(order.status)}<span class="spacer"></span>
      <button class="btn small" data-close>✕</button></div>
    <p><strong>${esc(order.customer_name)}</strong> · ${esc(order.customer_email)}<br>
      <span class="muted small">${esc(order.shipping_address)}</span></p>
    <table><tbody>${items.map((i) => `<tr><td>${esc(i.product_name)}</td><td class="num">× ${i.qty}</td>
      <td class="num">${money(i.line_total_cents)}</td></tr>`).join('')}
      <tr><td><strong>Total</strong></td><td></td><td class="num"><strong>${money(order.total_cents)}</strong></td></tr></tbody></table>
    ${order.tracking_number ? `<p>Tracking: <strong>${esc(order.tracking_number)}</strong></p>` : ''}
    ${next ? `<form id="advance-form" data-id="${order.id}" data-next="${next}">
        ${next === 'SHIPPED' ? '<label for="tracking_number">Tracking number (blank = auto-generate)</label><input id="tracking_number" name="tracking_number">' : ''}
        <label for="note">Note for the customer (optional)</label><input id="note" name="note" maxlength="150">
        <p></p><button class="btn primary" type="submit">${NEXT_LABEL[next]}</button>
        ${cancellable ? `<button class="btn danger" type="button" data-action="admin-cancel" data-id="${order.id}">Cancel &amp; refund</button>` : ''}
      </form>` : cancellable ? `<button class="btn danger" data-action="admin-cancel" data-id="${order.id}">Cancel order</button>` : ''}
    <h3 class="mt">Timeline</h3>
    <ul class="timeline">${events.map((e) => `<li><strong>${esc(e.status.replace('_', ' '))}</strong>
      <span class="small muted">by ${esc(e.actor)}</span><div class="small">${esc(e.note || '')}</div>
      <div class="small muted">${fmtDate(e.created_at)}</div></li>`).join('')}</ul>
    ${payments.length ? `<h3>Payments</h3>${payments.map((p) => `<div class="small">${statusPill(p.status)}
      ${money(p.amount_cents)} · ${esc(p.method)} ${p.card_brand ? esc(p.card_brand) + ' •••• ' + esc(p.card_last4) : esc(p.upi_id || '')}
      · ${esc(p.txn_ref)} <span class="muted">${esc(p.message || '')}</span></div>`).join('')}` : ''}`);
}

/* ---------------- customers ---------------- */
async function viewCustomers(q = '') {
  const { customers } = await api('GET', '/customers', { q });
  app.innerHTML = `
    <h1>Customers</h1>
    <form id="customer-filter" class="row"><input name="q" class="search" placeholder="Name, email or phone" value="${esc(q)}">
      <button class="btn" type="submit">Search</button></form><p></p>
    <div class="card table-wrap"><table>
      <thead><tr><th>Customer</th><th>Phone</th><th>Joined</th><th>Last login</th><th class="num">Orders</th>
        <th class="num">Spent</th><th>Status</th><th></th></tr></thead>
      <tbody>${customers.map((c) => `<tr class="clickable" data-action-row="customer" data-id="${c.id}">
        <td>${esc(c.name)}<div class="small muted">${esc(c.email)}</div></td><td>${esc(c.phone || '—')}</td>
        <td class="small">${fmtDate(c.created_at)}</td><td class="small">${fmtDate(c.last_login_at)}</td>
        <td class="num">${c.orders}</td><td class="num">${money(c.spent_cents)}</td>
        <td>${c.active == 1 ? '<span class="pill ok">Active</span>' : '<span class="pill bad">Disabled</span>'}</td>
        <td><button class="btn small ${c.active == 1 ? 'danger' : ''}" data-action="toggle-customer" data-id="${c.id}"
          data-active="${c.active == 1 ? 0 : 1}">${c.active == 1 ? 'Disable' : 'Enable'}</button></td></tr>`).join('')
        || '<tr><td colspan="8" class="empty">No customers yet.</td></tr>'}</tbody></table></div>`;
}

async function showCustomer(id) {
  const { customer: c, orders } = await api('GET', `/customers/${id}`);
  openModal(`
    <div class="row"><h2>${esc(c.name)}</h2><span class="spacer"></span><button class="btn small" data-close>✕</button></div>
    <p>${esc(c.email)}<br>${esc(c.phone || '')}<br><span class="muted">${esc(c.address || 'No address on file')}</span></p>
    <p class="small muted">Joined ${fmtDate(c.created_at)} · last login ${fmtDate(c.last_login_at)}</p>
    <table><thead><tr><th>Order</th><th>Placed</th><th>Status</th><th class="num">Total</th></tr></thead>
    <tbody>${orders.map((o) => `<tr class="clickable" data-action-row="order" data-id="${o.id}"><td>#${o.id}</td>
      <td class="small">${fmtDate(o.created_at)}</td><td>${statusPill(o.status)}</td><td class="num">${money(o.total_cents)}</td></tr>`).join('')
      || '<tr><td colspan="4" class="muted">No orders</td></tr>'}</tbody></table>`);
}

/* ---------------- reports ---------------- */
async function viewReports(days = 30) {
  const [{ categories }, { inventory }, { products: top }, { sales }] = await Promise.all([
    api('GET', '/reports/categories', { days }),
    api('GET', '/reports/inventory'),
    api('GET', '/reports/top-products', { days, limit: 10 }),
    api('GET', '/reports/sales', { days }),
  ]);
  const catMax = Math.max(1, ...categories.map((c) => Number(c.revenue_cents)));
  const totalRev = sales.reduce((a, d) => a + Number(d.revenue_cents), 0);
  const totalOrders = sales.reduce((a, d) => a + Number(d.orders), 0);
  app.innerHTML = `
    <div class="row"><h1>Reports</h1><span class="spacer"></span>
      <select id="report-days" data-action="report-days" aria-label="Period">
        ${[7, 30, 90, 365].map((d) => `<option value="${d}" ${d === days ? 'selected' : ''}>Last ${d} days</option>`).join('')}
      </select>
      <a class="btn" href="${API_BASE}/reports/orders.csv?days=${days}">Download orders CSV</a></div>
    <div class="kpis">
      <div class="card kpi"><div class="label">Revenue</div><div class="value">${money(totalRev)}</div></div>
      <div class="card kpi"><div class="label">Paid orders</div><div class="value">${totalOrders}</div></div>
      <div class="card kpi"><div class="label">Avg order value</div><div class="value">${money(totalOrders ? totalRev / totalOrders : 0)}</div></div>
    </div><p></p>
    <div class="two-col">
      <section class="card">
        <h2>Best sellers</h2>
        <table><thead><tr><th>Product</th><th class="num">Units</th><th class="num">Revenue</th></tr></thead>
        <tbody>${top.map((p) => `<tr><td>${esc(p.product_name)}</td><td class="num">${p.units}</td>
          <td class="num">${money(p.revenue_cents)}</td></tr>`).join('') || '<tr><td colspan="3" class="muted">No sales in this period.</td></tr>'}</tbody></table>
      </section>
      <aside class="card">
        <h2>Revenue by category</h2>
        ${categories.map((c) => `<div class="hbar"><span>${esc(c.category)}</span>
          <div class="track"><div class="fill" data-w="${(Number(c.revenue_cents) / catMax) * 100}"></div></div>
          <span class="num small">${money(c.revenue_cents)}</span></div>`).join('') || '<p class="muted">No sales in this period.</p>'}
      </aside>
    </div><p></p>
    <section class="card table-wrap">
      <h2>Inventory levels</h2>
      <table><thead><tr><th>Product</th><th>Category</th><th class="num">Stock</th><th class="num">Reorder at</th>
        <th class="num">Sold (30d)</th><th class="num">Days of cover</th><th class="num">Stock value</th></tr></thead>
      <tbody>${inventory.map((p) => {
        const perDay = p.sold_30d / 30;
        const cover = perDay > 0 ? Math.floor(p.stock / perDay) : '∞';
        return `<tr><td>${esc(p.name)}<div class="small muted">${esc(p.sku)}</div></td><td>${esc(p.category)}</td>
          <td class="num"><span class="pill ${p.stock == 0 ? 'bad' : p.low_stock == 1 ? 'warn' : 'ok'}">${p.stock}</span></td>
          <td class="num">${p.reorder_level}</td><td class="num">${p.sold_30d}</td><td class="num">${cover}</td>
          <td class="num">${money(p.stock_value_cents)}</td></tr>`;
      }).join('')}</tbody></table>
    </section>`;
  applyStyles(app);
}

/* ---------------- system (OS / IPC view) ---------------- */
let systemTimer = null;

async function viewSystem() {
  const [{ live: l, daemon: d, daemon_events: evs }, { lines }] = await Promise.all([
    api('GET', '/reports/system'), api('GET', '/reports/activity', { lines: 15 }),
  ]);
  const kv = (k, v, hint = '') => `<tr><td>${k}${hint ? `<div class="small muted">${hint}</div>` : ''}</td><td class="num">${v}</td></tr>`;
  const ago = (ms) => { const s = Math.round((Date.now() - ms) / 1000); return s < 60 ? `${s}s ago` : `${Math.round(s / 60)}m ago`; };
  app.innerHTML = `
    <div class="row"><h1>System (live)</h1><span class="spacer"></span>
      <span class="small muted">refreshes every 3 s</span>
      <button class="btn" data-action="daemon-run">Run maintenance now</button></div>
    <div class="kpis">
      <div class="card kpi"><div class="label">Daemon</div><div class="value">${d ? '<span class="pill ok">running</span>' : '<span class="pill bad">offline</span>'}</div></div>
      <div class="card kpi"><div class="label">Requests served</div><div class="value num">${l ? l.requests : '—'}</div></div>
      <div class="card kpi"><div class="label">In flight / peak</div><div class="value num">${l ? `${l.in_flight} / ${l.peak_in_flight}` : '—'}</div></div>
      <div class="card kpi"><div class="label">Heavy slots in use</div><div class="value num">${l ? `${l.heavy_in_use} / ${l.heavy_slots}` : '—'}</div></div>
    </div><p></p>
    <div class="two-col">
      <section class="card">
        <h2>Web server processes <span class="small muted">POSIX shared memory, guarded by a semaphore</span></h2>
        ${l ? `<table><tbody>
          ${kv('Requests (2xx / 4xx / 5xx)', `${l.status_2xx} / ${l.status_4xx} / ${l.status_5xx}`, `average ${l.avg_ms} ms, each one a separate api.cgi process`)}
          ${kv('Logins ok / failed', `${l.logins_ok} / ${l.logins_failed}`)}
          ${kv('Orders placed / payments ok / declined', `${l.orders_placed} / ${l.payments_ok} / ${l.payments_declined}`)}
          ${kv('Events sent to daemon / dropped', `${l.events_sent} / ${l.events_dropped}`, 'SysV message queue, msgsnd with IPC_NOWAIT')}
          ${kv('Heavy semaphore: peak / had to wait', `${l.heavy_peak} / ${l.heavy_waits}`, `counting semaphore, ${l.heavy_slots} slots for password hashing and exports`)}
          ${kv('This request was served by', `pid ${l.my_pid}`)}
        </tbody></table>
        <h3 class="mt">Most recent requests</h3>
        <table><thead><tr><th>PID</th><th>Request</th><th class="num">Status</th><th class="num">ms</th><th>When</th></tr></thead>
        <tbody>${l.recent.map((r) => `<tr><td class="num">${r.pid}</td><td>${esc(r.method)} ${esc(r.path)}</td>
          <td class="num">${r.status}</td><td class="num">${r.ms}</td><td class="small muted">${ago(r.at_ms)}</td></tr>`).join('')}</tbody></table>`
        : '<p class="muted">Shared memory not available.</p>'}
      </section>
      <aside class="stack">
        <div class="card">
          <h2>retailstored <span class="small muted">via its Unix socket</span></h2>
          ${d ? `<table><tbody>
            ${kv('PID / uptime', `${d.pid} / ${Math.floor(d.uptime_sec / 60)}m ${d.uptime_sec % 60}s`)}
            ${kv('Worker threads', d.workers, 'consumers of the bounded buffer')}
            ${kv('Message queue / buffer', `${d.queue_messages} / ${d.buffer_items} of ${d.buffer_capacity}`)}
            ${kv('Events processed', d.events_processed, `avg latency ${d.avg_event_latency_ms} ms`)}
            ${kv('Alerts raised / resolved', `${d.alerts_raised} / ${d.alerts_resolved}`)}
            ${kv('Orders expired', d.orders_expired)}
            ${kv('Notifications sent', d.notifications)}
            ${kv('Maintenance cycles', d.cycles, `last ${d.last_cycle_ago_sec}s ago, took ${d.last_cycle_ms} ms`)}
            ${kv('Report workers (fork+exec)', `${d.report_runs} run, ${d.report_failures} failed`)}
          </tbody></table>` : '<p class="muted">The daemon is not running: events are dropped and alerts wait for it.</p>'}
        </div>
        <div class="card">
          <h2>Recent daemon events</h2>
          ${evs.length ? `<table><tbody>${evs.slice().reverse().map((e) => `<tr><td><strong>${esc(e.kind)}</strong> #${e.id}
            <div class="small muted">${esc(e.text)}</div></td><td class="num small">${e.latency_ms} ms<div class="muted">${ago(e.at_ms)}</div></td></tr>`).join('')}</tbody></table>`
            : '<p class="muted">No events yet.</p>'}
        </div>
      </aside>
    </div><p></p>
    <section class="card"><h2>Audit log <span class="small muted">last 15 lines, read backwards with lseek()</span></h2>
      <pre class="log">${lines.map(esc).join('\n') || 'empty'}</pre></section>`;
}

/* ---------------- router ---------------- */
async function route() {
  const hash = location.hash || '#/dashboard';
  const [path, qs] = hash.slice(1).split('?');
  document.querySelectorAll('#sidebar a').forEach((a) => a.classList.toggle('active', hash.startsWith(a.getAttribute('href'))));
  closeModal();
  clearInterval(systemTimer);
  if (path === '/system')
    systemTimer = setInterval(() => { if (!document.getElementById('modal')) viewSystem().catch(() => {}); }, 3000);
  try {
    if (path === '/products') await viewProducts();
    else if (path === '/orders') {
      const st = new URLSearchParams(qs || '').get('status');
      if (st !== null) orderFilter.status = st;
      await viewOrders();
    } else if (path === '/customers') await viewCustomers();
    else if (path === '/reports') await viewReports();
    else if (path === '/system') await viewSystem();
    else await viewDashboard();
  } catch (e) {
    if (e.status === 401 || e.status === 403) return showLogin();
    app.innerHTML = `<div class="card empty">${esc(e.message)}</div>`;
  }
}

function showLogin() {
  document.getElementById('shell').classList.add('hidden');
  document.getElementById('login').classList.remove('hidden');
}
function showShell() {
  document.getElementById('login').classList.add('hidden');
  document.getElementById('shell').classList.remove('hidden');
  document.getElementById('admin-user').textContent = me.email;
}

/* ---------------- events ---------------- */
document.addEventListener('click', async (e) => {
  const link = e.target.closest('tr[data-href]');
  if (link) { location.hash = link.dataset.href; return; }
  const btn = e.target.closest('[data-action]');
  const row = e.target.closest('[data-action-row]');
  if (!btn && row) {
    try {
      if (row.dataset.actionRow === 'order') await showOrder(row.dataset.id);
      if (row.dataset.actionRow === 'customer') await showCustomer(row.dataset.id);
    } catch (err) { toast(err.message, true); }
    return;
  }
  if (!btn || btn.tagName === 'SELECT') return;
  const { action: a, id } = btn.dataset;
  try {
    if (a === 'logout') {
      await api('POST', '/auth/logout'); me = null; showLogin();
    } else if (a === 'new-product') openModal(productForm(null));
    else if (a === 'edit-product') openModal(productForm(cache.products[id]));
    else if (a === 'stock') openModal(stockForm(id, btn.dataset.name));
    else if (a === 'history') await showHistory(id, btn.dataset.name);
    else if (a === 'delete-product') {
      if (!confirm(`Delete "${btn.dataset.name}"? Products with past orders are archived instead.`)) return;
      const r = await api('DELETE', `/products/${id}`);
      toast(r.message); await viewProducts();
    } else if (a === 'order-status-filter') {
      orderFilter.status = btn.dataset.status; await viewOrders();
    } else if (a === 'advance') {
      await api('POST', `/orders/${id}/status`, { status: btn.dataset.next });
      toast(`Order #${id} → ${btn.dataset.next}`); await viewOrders();
    } else if (a === 'admin-cancel') {
      const reason = prompt('Reason for cancelling (shown to the customer):', 'Out of stock');
      if (reason === null) return;
      await api('POST', `/orders/${id}/cancel`, { reason });
      closeModal(); toast(`Order #${id} cancelled, stock returned`); await route();
    } else if (a === 'daemon-run') {
      await api('POST', '/system/run'); toast('Maintenance cycle started'); setTimeout(() => viewSystem().catch(() => {}), 800);
    } else if (a === 'toggle-customer') {
      const r = await api('POST', `/customers/${id}/active`, { active: btn.dataset.active });
      toast(r.message); await viewCustomers();
    }
  } catch (err) { toast(err.message, true); }
});

document.addEventListener('change', async (e) => {
  if (e.target.dataset.action === 'report-days') {
    try { await viewReports(Number(e.target.value)); } catch (err) { toast(err.message, true); }
  }
});

document.addEventListener('submit', async (e) => {
  const f = e.target;
  e.preventDefault();
  try {
    await busy(f, async () => {
      const d = formData(f);
      if (f.id === 'login-form') {
        const r = await api('POST', '/auth/login', d);
        if (r.user.role !== 'admin') {
          await api('POST', '/auth/logout');
          throw new Error('This account is not an administrator');
        }
        me = r.user; showShell(); route();
      } else if (f.id === 'product-form') {
        if (f.dataset.id) await api('PUT', `/products/${f.dataset.id}`, d);
        else await api('POST', '/products', d);
        closeModal(); toast('Product saved'); await viewProducts();
      } else if (f.id === 'stock-form') {
        const r = await api('POST', `/products/${f.dataset.id}/stock`, d);
        closeModal(); toast(`Stock is now ${r.product.stock}`); await route();
      } else if (f.id === 'product-filter') {
        productFilter = { q: d.q || '', low: d.low ? 1 : 0 }; await viewProducts();
      } else if (f.id === 'order-filter') {
        orderFilter.q = d.q || ''; await viewOrders();
      } else if (f.id === 'customer-filter') {
        await viewCustomers(d.q || '');
      } else if (f.id === 'advance-form') {
        await api('POST', `/orders/${f.dataset.id}/status`, { status: f.dataset.next, ...d });
        toast('Order updated'); await showOrder(f.dataset.id);
        if (location.hash.startsWith('#/orders')) viewOrders().catch(() => {});
      }
    });
  } catch (err) { toast(err.message, true); }
});

window.addEventListener('hashchange', route);

(async function init() {
  try { ({ user: me } = await api('GET', '/auth/me')); } catch { me = null; }
  if (me && me.role === 'admin') { showShell(); route(); } else showLogin();
})();
