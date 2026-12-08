/* Game-independent driver helpers (driver_io.h): text output and script parsing. */
#include "driver_io.h"

u32 drvStrLen(const char *s) {
	u32 n = 0;
	while (s[n] != '\0')
		n++;
	return n;
}

char *drvAppendStr(char *dst, const char *s) {
	while (*s != '\0')
		*dst++ = *s++;
	return dst;
}

char *drvAppendInt(char *dst, s32 value) {
	char buf[12];
	s32 n = 0;
	u32 v = value < 0 ? (u32)-value : (u32)value;
	if (value < 0)
		*dst++ = '-';
	do {
		buf[n++] = (char)('0' + v % 10);
		v /= 10;
	} while (v != 0);
	while (n > 0)
		*dst++ = buf[--n];
	return dst;
}

char *drvAppendHex(char *dst, u32 value) {
	s32 shift;
	for (shift = 28; shift >= 0; shift -= 4)
		*dst++ = "0123456789abcdef"[(value >> shift) & 0xf];
	return dst;
}

char *drvAppendField(char *dst, const char *name, s32 value) {
	*dst++ = ' ';
	dst = drvAppendStr(dst, name);
	*dst++ = '=';
	return drvAppendInt(dst, value);
}

bool drvIsSpace(char c) {
	return c == ' ' || c == '\t' || c == '\r';
}

const char *drvParseInt(const char *p, s32 *out) {
	s32 value = 0;
	bool any = false;
	bool negative = false;
	while (drvIsSpace(*p))
		p++;
	if (*p == '-') {
		negative = true;
		p++;
	}
	if (p[0] == '0' && (p[1] == 'x' || p[1] == 'X')) {
		p += 2;
		for (;;) {
			char c = *p;
			s32 d;
			if (c >= '0' && c <= '9')
				d = c - '0';
			else if (c >= 'a' && c <= 'f')
				d = c - 'a' + 10;
			else if (c >= 'A' && c <= 'F')
				d = c - 'A' + 10;
			else
				break;
			value = value * 16 + d;
			any = true;
			p++;
		}
	} else {
		while (*p >= '0' && *p <= '9') {
			value = value * 10 + (*p - '0');
			any = true;
			p++;
		}
	}
	if (!any)
		return NULL;
	*out = negative ? -value : value;
	return p;
}


bool drvMatchWord(const char **pp, const char *word) {
	const char *p = *pp;
	while (*word != '\0') {
		if (*p++ != *word++)
			return false;
	}
	if (*p != '\0' && *p != '\n' && !drvIsSpace(*p))
		return false;
	*pp = p;
	return true;
}



const char *drvParseButtons(const char *p, const drvButton_t *buttons, u32 count, s32 *out) {
	u32 mask = 0;
	while (drvIsSpace(*p))
		p++;
	for (;;) {
		u32 i;
		bool found = false;
		for (i = 0; i < count; i++) {
			const char *q = buttons[i].name;
			const char *r = p;
			while (*q != '\0' && *r == *q) {
				q++;
				r++;
			}
			if (*q == '\0' && (*r == '+' || *r == '*' || *r == '\0' || *r == '\n' || drvIsSpace(*r))) {
				mask |= buttons[i].bit;
				p = r;
				found = true;
				break;
			}
		}
		if (!found)
			return NULL;
		if (*p != '+')
			break;
		p++;
	}
	*out = (s32)mask;
	return p;
}

void drvCopyWord(const char *p, char *dst, u32 max) {
	u32 n = 0;
	while (drvIsSpace(*p))
		p++;
	while (*p != '\0' && *p != '\n' && !drvIsSpace(*p) && n < max)
		dst[n++] = *p++;
	dst[n] = '\0';
}

