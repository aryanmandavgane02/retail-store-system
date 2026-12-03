-- Sample catalogue for demos. Prices are in paise (₹1 = 100).
-- Users are NOT seeded here: create the admin with `store-admin create-admin`.
USE retailstore;

INSERT INTO products (sku, name, description, category, price_cents, stock, reorder_level) VALUES
 ('ELEC-001', 'Wireless Mouse',          '2.4 GHz wireless mouse, 1600 DPI, silent clicks.',            'Electronics',  79900,  40, 10),
 ('ELEC-002', 'Mechanical Keyboard',     'Tenkeyless, hot-swappable switches, RGB backlight.',          'Electronics', 349900,  15,  5),
 ('ELEC-003', 'USB-C Hub (7-in-1)',      'HDMI 4K, 3x USB-A, SD/microSD, 100 W PD pass-through.',        'Electronics', 189900,   6,  5),
 ('ELEC-004', 'Noise-Cancelling Earbuds','Active noise cancellation, 30 h battery with case.',          'Electronics', 499900,  12,  4),
 ('BOOK-001', 'The C Programming Language','Kernighan & Ritchie, 2nd edition.',                         'Books',        54900,  25,  5),
 ('BOOK-002', 'Advanced Programming in the UNIX Environment','Stevens & Rago, 3rd edition.',            'Books',       119900,   8,  3),
 ('BOOK-003', 'Operating Systems: Three Easy Pieces','Arpaci-Dusseau, print edition.',                  'Books',        89900,   3,  3),
 ('HOME-001', 'Steel Water Bottle 1 L',  'Double-wall insulated, keeps cold for 24 h.',                 'Home',         64900,  60, 15),
 ('HOME-002', 'Desk Lamp (LED)',         'Adjustable colour temperature, USB charging port.',           'Home',        129900,  18,  5),
 ('HOME-003', 'Ceramic Coffee Mug',      '350 ml, microwave and dishwasher safe.',                      'Home',         29900, 100, 20),
 ('APPL-001', 'Cotton T-Shirt',          '100% combed cotton, regular fit, navy.',                      'Apparel',      49900,  50, 10),
 ('APPL-002', 'Hoodie',                  'Fleece-lined pullover hoodie, charcoal.',                     'Apparel',     149900,   4,  5);

-- Opening stock is recorded so the inventory log balances from day one.
INSERT INTO inventory_log (product_id, delta, stock_after, reason, note)
SELECT id, stock, stock, 'INITIAL', 'Opening stock' FROM products;
