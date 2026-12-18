/**
 * @file booking_draft.c
 * @brief Cài đặt các hàm trên BookingDraft.
 */
#include "booking/booking_draft.h"

#include <string.h>
#include "util/json_util.h"

BookingDraft g_booking;

void draft_reset(const char *flight_id, const char *return_flight_id,
                 int adults, int children, int infants, const char *flight_class) {
    guint generation = g_booking.generation + 1;
    memset(&g_booking, 0, sizeof g_booking);
    g_booking.generation = generation;

    g_strlcpy(g_booking.leg[LEG_OUT].flight_id, flight_id ? flight_id : "", sizeof g_booking.leg[LEG_OUT].flight_id);
    g_booking.leg_count = 1;
    if (return_flight_id && *return_flight_id) {
        g_strlcpy(g_booking.leg[LEG_BACK].flight_id, return_flight_id, sizeof g_booking.leg[LEG_BACK].flight_id);
        g_booking.leg_count = 2;
    }
    g_strlcpy(g_booking.flight_class, flight_class && *flight_class ? flight_class : "economy",
              sizeof g_booking.flight_class);
    g_booking.adults = CLAMP(adults, 1, 9);
    g_booking.children = CLAMP(children, 0, 9 - g_booking.adults);
    g_booking.infants = CLAMP(infants, 0, g_booking.adults);
    g_booking.count = g_booking.adults + g_booking.children + g_booking.infants;
    g_booking.hold_minutes = 10;

    int i = 0;
    for (int k = 0; k < g_booking.adults; k++) g_booking.pax[i++].type = PAX_ADULT;
    for (int k = 0; k < g_booking.children; k++) g_booking.pax[i++].type = PAX_CHILD;
    for (int k = 0; k < g_booking.infants; k++) g_booking.pax[i++].type = PAX_INFANT;
}

gboolean draft_is_round_trip(void) {
    return g_booking.leg_count == 2;
}

gboolean draft_loaded(void) {
    for (int l = 0; l < g_booking.leg_count; l++)
        if (!g_booking.leg[l].loaded) return FALSE;
    return g_booking.leg_count > 0;
}

int draft_leg_of(const char *flight_id) {
    for (int l = 0; l < g_booking.leg_count; l++)
        if (flight_id && strcmp(g_booking.leg[l].flight_id, flight_id) == 0) return l;
    return -1;
}

const char *draft_leg_title(int leg) {
    if (!draft_is_round_trip()) return "Chuyến bay";
    return leg == LEG_BACK ? "Chiều về" : "Chiều đi";
}

gint64 draft_leg_price(int leg, PassengerType type) {
    gint64 fare = g_booking.leg[leg].fare;
    switch (type) {
    case PAX_CHILD:  return fare * 75 / 100;
    case PAX_INFANT: return fare * 10 / 100;
    default:         return fare;
    }
}

gint64 draft_ticket_price(PassengerType type) {
    gint64 sum = 0;
    for (int l = 0; l < g_booking.leg_count; l++) sum += draft_leg_price(l, type);
    return sum;
}

gint64 draft_total(void) {
    if (g_booking.holding || g_booking.paid) return g_booking.total_amount;
    gint64 total = 0;
    for (int i = 0; i < g_booking.count; i++) total += draft_ticket_price(g_booking.pax[i].type);
    return total;
}

int draft_seated_count(void) {
    return g_booking.adults + g_booking.children;
}

const char *draft_type_code(PassengerType type) {
    return type == PAX_CHILD ? "child" : type == PAX_INFANT ? "infant" : "adult";
}

const char *draft_type_label(PassengerType type) {
    return type == PAX_CHILD ? "Trẻ em" : type == PAX_INFANT ? "Em bé" : "Người lớn";
}

char *draft_passenger_name(int i) {
    const Passenger *p = &g_booking.pax[i];
    if (*p->last_name || *p->first_name)
        return g_strstrip(g_strdup_printf("%s %s", p->last_name, p->first_name));
    return g_strdup_printf("Hành khách %d", i + 1);
}

char *draft_seat_list(int leg) {
    GString *out = g_string_new(NULL);
    for (int i = 0; i < g_booking.count; i++) {
        if (!*g_booking.pax[i].seat[leg]) continue;
        if (out->len) g_string_append(out, ", ");
        g_string_append(out, g_booking.pax[i].seat[leg]);
    }
    return g_string_free(out, FALSE);
}

char *draft_create_payload(void) {
    gboolean round_trip = draft_is_round_trip();
    JsonBuilder *b = json_begin();
    json_add_str(b, "flightId", g_booking.leg[LEG_OUT].flight_id);
    if (round_trip) json_add_str(b, "returnFlightId", g_booking.leg[LEG_BACK].flight_id);
    json_add_str(b, "class", g_booking.flight_class);

    json_builder_set_member_name(b, "contact");
    json_builder_begin_object(b);
    json_add_str(b, "name", g_booking.contact_name);
    json_add_str(b, "email", g_booking.contact_email);
    json_add_str(b, "phone", g_booking.contact_phone);
    json_builder_end_object(b);

    json_builder_set_member_name(b, "passengers");
    json_builder_begin_array(b);
    for (int i = 0; i < g_booking.count; i++) {
        const Passenger *p = &g_booking.pax[i];
        json_builder_begin_object(b);
        json_add_str(b, "type", draft_type_code(p->type));
        json_add_str(b, "lastName", p->last_name);
        json_add_str(b, "firstName", p->first_name);
        json_add_str(b, "gender", p->gender);
        json_add_str(b, "dateOfBirth", p->birth);
        json_add_str(b, "idNumber", p->id_number);
        json_add_str(b, "seatCode", p->seat[LEG_OUT]);
        if (round_trip) json_add_str(b, "returnSeatCode", p->seat[LEG_BACK]);
        json_builder_end_object(b);
    }
    json_builder_end_array(b);
    return json_finish(b);
}
