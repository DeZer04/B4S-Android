"""Open replacement for the PC port's private scripts/link_libc.py: only encode_id,
which scripts/link_modules.py imports."""

ID_CODES = 'ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+-'


def encode_id(n):
    """Module/library ID as spelled in symbol names ("NID#lib#mod")."""
    if n < 0x40:
        return ID_CODES[n]
    if n < 0x1000:
        return ID_CODES[(n >> 6) & 63] + ID_CODES[n & 63]
    return ID_CODES[(n >> 12) & 63] + ID_CODES[(n >> 6) & 63] + ID_CODES[n & 63]
