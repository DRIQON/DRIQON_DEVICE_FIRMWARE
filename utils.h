#ifndef DRIQON_UTILS_H
#define DRIQON_UTILS_H

// ============================================================
// utils.h — small standalone helpers with no other dependencies
// ============================================================

String normalizeMacAddress(String mac)
{
    String normalized;

    for (size_t i = 0; i < mac.length(); i++)
    {
        char c = mac.charAt(i);

        if (isxdigit(c))
        {
            normalized += (char)toupper(c);
        }
    }

    return normalized;
}

#endif // DRIQON_UTILS_H
