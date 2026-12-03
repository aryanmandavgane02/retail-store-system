/* payment.h - SIMULATED payment gateway.
 *
 * No real money moves. The module validates input the way a real gateway's
 * client-side checks would (Luhn checksum, expiry, CVV, UPI ID format) and
 * returns approved/declined. A real deployment would replace payment_charge()
 * with an HTTPS call to a provider (Razorpay, Stripe, ...) and keep the rest.
 *
 * Test cards:  4111 1111 1111 1111  -> approved (Visa)
 *              5555 5555 5555 4444  -> approved (Mastercard)
 *              4000 0000 0000 0002  -> declined (insufficient funds)
 * UPI:         anything@bank        -> approved;  fail@upi -> declined
 */
#ifndef RS_PAYMENT_H
#define RS_PAYMENT_H

typedef struct {
    const char *method;       /* "CARD" or "UPI" */
    const char *card_number;  /* digits, spaces allowed */
    const char *exp_month;    /* 1..12 */
    const char *exp_year;     /* 4-digit or 2-digit */
    const char *cvv;
    const char *holder;
    const char *upi_id;
    long long   amount_cents;
} PaymentRequest;

typedef struct {
    int  approved;            /* 1 = charge succeeded */
    int  invalid;             /* 1 = input rejected before charging (client error) */
    char message[128];
    char brand[20];
    char last4[5];
    char txn_ref[21];
} PaymentResult;

void payment_charge(const PaymentRequest *rq, PaymentResult *out);

/* Exposed for unit tests. */
int luhn_valid(const char *digits);

#endif
