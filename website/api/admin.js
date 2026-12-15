import crypto from 'crypto';

function genLoginId() {
  const part = () => crypto.randomBytes(2).toString('hex').toUpperCase();
  return `VIN-${part()}-${part()}`;
}

export default async function handler(req, res) {
  const adminPass = process.env.ADMIN_PASSWORD;
  const sbUrl = (process.env.SUPABASE_URL || '').replace(/\/+$/, '');
  const sbKey = process.env.SUPABASE_SERVICE_ROLE_KEY;

  if (!sbUrl || !sbKey || !adminPass) {
    return res.status(500).json({ error: 'Server missing SUPABASE_URL, SUPABASE_SERVICE_ROLE_KEY, or ADMIN_PASSWORD env vars.' });
  }

  if (req.headers['x-admin-password'] !== adminPass) {
    return res.status(401).json({ error: 'Invalid admin password.' });
  }

  const { action, id, email, password, ban_duration } = req.body || {};
  let path = '';
  let method = 'GET';
  let body = null;

  switch (action) {
    case 'list':
      path = '/auth/v1/admin/users?page=1&per_page=200';
      method = 'GET';
      break;
    case 'create': {
      const login_id = genLoginId();
      path = '/auth/v1/admin/users';
      method = 'POST';
      body = { email, password, email_confirm: true, app_metadata: { admin_assigned_password: password, login_id } };
      break;
    }
    case 'set_password':
      path = `/auth/v1/admin/users/${encodeURIComponent(id)}`;
      method = 'PUT';
      body = { password, app_metadata: { admin_assigned_password: password } };
      break;
    case 'gen_login_id': {
      const login_id = genLoginId();
      path = `/auth/v1/admin/users/${encodeURIComponent(id)}`;
      method = 'PUT';
      body = { app_metadata: { login_id } };
      break;
    }
    case 'ban':
      path = `/auth/v1/admin/users/${encodeURIComponent(id)}`;
      method = 'PUT';
      body = { ban_duration };
      break;
    case 'magic_link':
      path = '/auth/v1/admin/generate_link';
      method = 'POST';
      body = { type: 'magiclink', email };
      break;
    case 'send_reset':
      path = '/auth/v1/recover';
      method = 'POST';
      body = { email };
      break;
    case 'delete':
      path = `/auth/v1/admin/users/${encodeURIComponent(id)}`;
      method = 'DELETE';
      break;
    default:
      return res.status(400).json({ error: 'Unknown action.' });
  }

  try {
    const r = await fetch(sbUrl + path, {
      method,
      headers: {
        apikey: sbKey,
        Authorization: `Bearer ${sbKey}`,
        'Content-Type': 'application/json'
      },
      body: body ? JSON.stringify(body) : undefined
    });
    const text = await r.text();
    let data = {};
    try { data = text ? JSON.parse(text) : {}; } catch { data = { raw: text }; }

    if (r.ok && action === 'create' && process.env.RESEND_API_KEY) {
      const from = process.env.RESEND_FROM || 'Vincenzo <onboarding@resend.dev>';
      await fetch('https://api.resend.com/emails', {
        method: 'POST',
        headers: {
          Authorization: `Bearer ${process.env.RESEND_API_KEY}`,
          'Content-Type': 'application/json'
        },
        body: JSON.stringify({
          from,
          to: [email],
          subject: 'Your Vincenzo Account & Login ID',
          text: `Your Vincenzo account has been created.\n\nLogin ID: ${body.app_metadata.login_id}\nEmail: ${email}\nPassword: ${password}\n\nYou can sign in using your Login ID (no password needed) or your email & password.`
        })
      }).catch(() => {});
    }

    return res.status(r.status).json(data);
  } catch (err) {
    return res.status(500).json({ error: err.message });
  }
}
