#include "payment.h"
#include "security.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

int luhn_valid(const char *d)
{
    size_t n = strlen(d);
    int sum = 0, dbl = 0;
    if (n < 12 || n > 19)
        return 0;
    for (size_t i = n; i-- > 0;) {
        if (!isdigit((unsigned char)d[i]))
            return 0;
        int v = d[i] - '0';
        if (dbl) {
            v *= 2;
            if (v > 9)
                v -= 9;
        }
        sum += v;
        dbl = !dbl;
    }
    return sum % 10 == 0;
}

static const char *brand_of(const char *d)
{
    if (d[0] == '4') return "VISA";
    if (d[0] == '5' && d[1] >= '1' && d[1] <= '5') return "MASTERCARD";
    if (d[0] == '2') return "MASTERCARD";
    if (d[0] == '3' && (d[1] == '4' || d[1] == '7')) return "AMEX";
    if (d[0] == '6') return "RUPAY";
    return "CARD";
}

static void fail(PaymentResult *o, int invalid, const char *msg)
{
    o->approved = 0;
    o->invalid = invalid;
    snprintf(o->message, sizeof o->message, "%s", msg);
}

static int all_digits(const char *s, size_t lo, size_t hi)
{
    size_t n = strlen(s);
    if (n < lo || n > hi)
        return 0;
    for (; *s; s++)
        if (!isdigit((unsigned char)*s))
            return 0;
    return 1;
}

static int upi_valid(const char *u)
{
    const char *at = strchr(u, '@');
    if (!at || at == u || !at[1] || strchr(at + 1, '@') || strlen(u) > 100)
        return 0;
    for (const char *p = u; *p; p++)
        if (!(isalnum((unsigned char)*p) || *p == '.' || *p == '-' || *p == '_' || *p == '@'))
            return 0;
    return 1;
}

void payment_charge(const PaymentRequest *rq, PaymentResult *o)
{
    memset(o, 0, sizeof *o);
    if (random_hex(o->txn_ref + 4, 8) != 0) {
        fail(o, 0, "Payment gateway unavailable");
        return;
    }
    memcpy(o->txn_ref, "TXN-", 4);   /* TXN- + 16 hex = 20 chars */

    if (rq->amount_cents <= 0) {
        fail(o, 1, "Nothing to pay");
        return;
    }

    if (rq->method && strcmp(rq->method, "UPI") == 0) {
        if (!rq->upi_id || !upi_valid(rq->upi_id)) {
            fail(o, 1, "Enter a valid UPI ID, e.g. name@bank");
            return;
        }
        if (strncmp(rq->upi_id, "fail@", 5) == 0) {
            fail(o, 0, "UPI payment declined by bank");
            return;
        }
        o->approved = 1;
        snprintf(o->message, sizeof o->message, "UPI payment approved");
        return;
    }

    /* Card: strip spaces/dashes from the number. */
    char digits[24] = {0};
    size_t k = 0;
    for (const char *p = rq->card_number ? rq->card_number : ""; *p && k < sizeof digits - 1; p++) {
        if (*p == ' ' || *p == '-')
            continue;
        digits[k++] = *p;
    }
    if (!luhn_valid(digits)) {
        fail(o, 1, "Card number is not valid");
        return;
    }
    if (!rq->holder || strlen(rq->holder) < 2) {
        fail(o, 1, "Enter the name on the card");
        return;
    }
    int mm = rq->exp_month ? atoi(rq->exp_month) : 0;
    int yy = rq->exp_year ? atoi(rq->exp_year) : 0;
    if (yy < 100)
        yy += 2000;
    if (mm < 1 || mm > 12) {
        fail(o, 1, "Expiry month is not valid");
        return;
    }
    time_t now = time(NULL);
    struct tm tm;
    localtime_r(&now, &tm);
    int cur = (tm.tm_year + 1900) * 12 + tm.tm_mon;   /* months since year 0 */
    if (yy * 12 + (mm - 1) < cur) {
        fail(o, 1, "Card has expired");
        return;
    }
    snprintf(o->brand, sizeof o->brand, "%s", brand_of(digits));
    size_t cvv_len = strcmp(o->brand, "AMEX") == 0 ? 4 : 3;
    if (!rq->cvv || !all_digits(rq->cvv, cvv_len, cvv_len)) {
        fail(o, 1, "CVV is not valid");
        return;
    }
    snprintf(o->last4, sizeof o->last4, "%s", digits + strlen(digits) - 4);

    if (strcmp(digits, "4000000000000002") == 0) {
        fail(o, 0, "Card declined: insufficient funds");
        return;
    }
    o->approved = 1;
    snprintf(o->message, sizeof o->message, "Payment approved");
}
