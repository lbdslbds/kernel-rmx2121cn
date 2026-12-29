/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef RMX_MTK_MGMT_H
#define RMX_MTK_MGMT_H

/* One linear initialization exchange. Slot 31 is the UFSHCD reserved
 * command slot. No PRD, outgoing payload, descriptor or attribute write.
 * No generic Query request is accepted after the boot handshake.
 */
enum rmx_init_op {
	M_INIT_NOP, M_INIT_SET, M_INIT_POLL, M_INIT_DEVICE, M_INIT_UNIT, M_INIT_DONE
};

struct rmx_init_seq {
	u32 next, sent, done, nop, set, polls, clear, desc, unit, version;
	u32 ocs, code, response, echo, seg, length, value, failure;
};

static inline bool rmx_mtk_req(u32 op, const u8 *p)
{
	u8 expect[32] = { 0 };
	u32 i;

	if (op >= M_INIT_DONE)
		return false;
	expect[3] = 31;
	if (op != M_INIT_NOP) {
		expect[0] = 0x16;
		expect[5] = op == M_INIT_SET ? 0x81 : 1;
		if (op == M_INIT_DEVICE || op == M_INIT_UNIT) {
			expect[12] = 1;
			expect[13] = expect[14] = op == M_INIT_DEVICE ? 0 : 2;
			expect[19] = 255;
		} else {
			expect[12] = op == M_INIT_SET ? 6 : 5;
			expect[13] = 1;
		}
	}
	for (i = 0; i < 32; i++)
		if (p[i] != expect[i])
			return false;
	return true;
}

static inline bool rmx_mtk_permit(struct rmx_init_seq *m, const u8 *req)
{
	if (m->failure || m->sent != m->done || !rmx_mtk_req(m->next, req))
		return false;
	switch (m->next) {
	case M_INIT_NOP:
		return !m->sent;
	case M_INIT_SET:
		return m->sent == 1 && m->nop == 1 && !m->set;
	case M_INIT_POLL:
		return m->set == 1 && !m->clear && m->polls < 1500;
	case M_INIT_DEVICE:
		return m->clear == 1 && !m->desc;
	case M_INIT_UNIT:
		return m->desc == 1 && !m->unit;
	default:
		return false;
	}
}

static inline bool rmx_mtk_response(struct rmx_init_seq *m, const u8 *p, u32 blocks)
{
	const u8 *desc = p + 32;
	u32 op = m->next;

	m->code = p[0];
	m->response = p[6];
	m->echo = ((u32)p[5] << 24) | ((u32)p[12] << 16) | ((u32)p[13] << 8) | p[14];
	m->seg = ((u32)p[10] << 8) | p[11];
	m->length = ((u32)p[18] << 8) | p[19];
	m->value = rmx_read_be32(p + 20);
	if (m->failure || m->ocs || m->sent != m->done + 1 ||
	    p[3] != 31 || p[1] || p[2] || p[4] || p[6] || p[7] || p[8] || p[9] ||
	    p[15] || p[16] || p[17] || rmx_read_be32(p + 24) || rmx_read_be32(p + 28))
		return false;
	if (op == M_INIT_NOP) {
		if (m->code != 0x20 || m->seg || m->length || m->value || m->echo)
			return false;
		m->nop++;
		m->next = M_INIT_SET;
	} else if (m->code != 0x36 || op >= M_INIT_DONE) {
		return false;
	} else if (op == M_INIT_SET || op == M_INIT_POLL) {
		if (m->seg || m->length || m->value > 1 ||
		    m->echo != (op == M_INIT_SET ? 0x81060100U : 0x01050100U))
			return false;
		if (op == M_INIT_SET) {
			m->set++;
			m->next = M_INIT_POLL;
		} else {
			m->polls++;
			if (!m->value) {
				m->clear++;
				m->next = M_INIT_DEVICE;
			}
		}
	} else {
		if (m->value || m->seg != m->length || m->seg > 255 || m->seg < 19 ||
		    desc[0] != m->length || desc[1] != p[13])
			return false;
		if (op == M_INIT_DEVICE) {
			if (m->echo != 0x01010000U || desc[2] || desc[6] < 3 || desc[6] > 8)
				return false;
			m->version = ((u32)desc[16] << 8) | desc[17];
			if (m->version < 0x200 || m->version >= 0x400)
				return false;
			m->desc++;
			m->next = M_INIT_UNIT;
		} else {
			if (m->echo != 0x01010202U || desc[2] != 2 || desc[3] != 1 ||
			    desc[10] != 12 || rmx_read_be32(desc + 11) ||
			    !blocks || rmx_read_be32(desc + 15) != blocks)
				return false;
			m->unit++;
			m->next = M_INIT_DONE;
		}
	}
	m->done++;
	return true;
}

static inline bool rmx_mtk_complete(const struct rmx_init_seq *m)
{
	return !m->failure && m->next == M_INIT_DONE && m->sent == m->done &&
	       m->done == 4 + m->polls && m->polls && m->nop == 1 && m->set == 1 &&
	       m->clear == 1 && m->desc == 1 && m->unit == 1;
}
#endif
