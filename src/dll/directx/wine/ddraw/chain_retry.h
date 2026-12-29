/*
 * PROJECT:     LiberNT DirectDraw
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     When a swap chain that failed is tried again
 * COPYRIGHT:   Copyright 2026 LiberNT
 */

#pragma once

class DDrawChainRetry
{
public:
    static const unsigned LongestPause = 64;

    /* Asked once for each picture */
    bool MayTry()
    {
        if (!m_left) return true;
        --m_left;
        return false;
    }

    void Worked()
    {
        m_pause = 0;
        m_left = 0;
    }

    void Failed()
    {
        m_pause = !m_pause ? 1 : m_pause < LongestPause ? m_pause * 2 : LongestPause;
        m_left = m_pause;
    }

    bool Works() const
    {
        return !m_pause;
    }

private:
    unsigned m_pause = 0;
    unsigned m_left = 0;
};
