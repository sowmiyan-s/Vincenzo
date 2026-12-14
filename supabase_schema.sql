-- ============================================================================
-- Vincenzo (QuickSearch) — Supabase Schema for Cloud Cookie Sync
-- Run this SQL in your Supabase Dashboard -> SQL Editor.
-- ============================================================================

-- 1. Create table to store per-user encrypted/serialized browser cookies
create table if not exists public.user_cookies (
  id uuid primary key default gen_random_uuid(),
  user_id uuid not null unique references auth.users(id) on delete cascade,
  cookies_json text not null default '[]',
  cookie_count integer not null default 0,
  updated_at timestamptz not null default now()
);

-- 2. Enable Row-Level Security (RLS) so users can ONLY access their own cookies
alter table public.user_cookies enable row level security;

drop policy if exists "Users can view their own cookies" on public.user_cookies;
create policy "Users can view their own cookies"
  on public.user_cookies
  for select
  using (auth.uid() = user_id);

drop policy if exists "Users can insert their own cookies" on public.user_cookies;
create policy "Users can insert their own cookies"
  on public.user_cookies
  for insert
  with check (auth.uid() = user_id);

drop policy if exists "Users can update their own cookies" on public.user_cookies;
create policy "Users can update their own cookies"
  on public.user_cookies
  for update
  using (auth.uid() = user_id)
  with check (auth.uid() = user_id);

drop policy if exists "Users can delete their own cookies" on public.user_cookies;
create policy "Users can delete their own cookies"
  on public.user_cookies
  for delete
  using (auth.uid() = user_id);

-- 3. Auto-update updated_at timestamp on upsert/update
create or replace function public.handle_user_cookies_updated_at()
returns trigger as $$
begin
  new.updated_at = now();
  return new;
end;
$$ language plpgsql;

drop trigger if exists on_user_cookies_updated on public.user_cookies;
create trigger on_user_cookies_updated
  before update on public.user_cookies
  for each row
  execute function public.handle_user_cookies_updated_at();

-- ============================================================================
-- 4. Zero-Knowledge Encrypted Password Vault (per-user, client-side AES-256-GCM)
--    Plaintext passwords are NEVER sent to or stored in Supabase.
-- ============================================================================
create table if not exists public.user_vault (
  id uuid primary key default gen_random_uuid(),
  user_id uuid not null references auth.users(id) on delete cascade,
  site_origin text not null,
  username_enc text not null,
  password_enc text not null,
  iv text not null,
  auth_tag text not null,
  salt text not null,
  updated_at timestamptz not null default now(),
  unique (user_id, site_origin, username_enc)
);

alter table public.user_vault enable row level security;

drop policy if exists "Users can view their own vault" on public.user_vault;
create policy "Users can view their own vault"
  on public.user_vault
  for select
  using (auth.uid() = user_id);

drop policy if exists "Users can insert their own vault" on public.user_vault;
create policy "Users can insert their own vault"
  on public.user_vault
  for insert
  with check (auth.uid() = user_id);

drop policy if exists "Users can update their own vault" on public.user_vault;
create policy "Users can update their own vault"
  on public.user_vault
  for update
  using (auth.uid() = user_id)
  with check (auth.uid() = user_id);

drop policy if exists "Users can delete their own vault" on public.user_vault;
create policy "Users can delete their own vault"
  on public.user_vault
  for delete
  using (auth.uid() = user_id);

drop trigger if exists on_user_vault_updated on public.user_vault;
create trigger on_user_vault_updated
  before update on public.user_vault
  for each row
  execute function public.handle_user_cookies_updated_at();
