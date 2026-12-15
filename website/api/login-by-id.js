export default async function handler(req, res) {
  if (req.method !== 'POST') {
    return res.status(405).json({ error: 'Method not allowed.' });
  }

  const sbUrl = (process.env.SUPABASE_URL || '').replace(/\/+$/, '');
  const sbKey = process.env.SUPABASE_SERVICE_ROLE_KEY;
  if (!sbUrl || !sbKey) {
    return res.status(500).json({ error: 'Server missing SUPABASE_URL or SUPABASE_SERVICE_ROLE_KEY.' });
  }

  const loginId = ((req.body && req.body.login_id) || '').trim().toUpperCase();
  if (!loginId) {
    return res.status(400).json({ error: 'login_id is required.' });
  }

  try {
    const listRes = await fetch(`${sbUrl}/auth/v1/admin/users?page=1&per_page=200`, {
      headers: { apikey: sbKey, Authorization: `Bearer ${sbKey}` }
    });
    const listData = await listRes.json();
    const user = (listData.users || []).find(
      u => u.app_metadata && String(u.app_metadata.login_id || '').toUpperCase() === loginId
    );
    if (!user || !user.email) {
      return res.status(404).json({ error: 'Invalid Login ID.' });
    }
    if (user.banned_until && new Date(user.banned_until) > new Date()) {
      return res.status(403).json({ error: 'Account is banned.' });
    }

    const linkRes = await fetch(`${sbUrl}/auth/v1/admin/generate_link`, {
      method: 'POST',
      headers: {
        apikey: sbKey,
        Authorization: `Bearer ${sbKey}`,
        'Content-Type': 'application/json'
      },
      body: JSON.stringify({ type: 'magiclink', email: user.email })
    });
    const linkData = await linkRes.json();
    if (!linkRes.ok || !linkData.hashed_token) {
      return res.status(500).json({ error: 'Failed to generate session.' });
    }

    const verifyRes = await fetch(`${sbUrl}/auth/v1/verify`, {
      method: 'POST',
      headers: { apikey: sbKey, 'Content-Type': 'application/json' },
      body: JSON.stringify({ type: 'magiclink', token_hash: linkData.hashed_token })
    });
    const session = await verifyRes.json();
    return res.status(verifyRes.status).json(session);
  } catch (err) {
    return res.status(500).json({ error: err.message });
  }
}
