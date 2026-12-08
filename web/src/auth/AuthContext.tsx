import { createContext, useCallback, useContext, useEffect, useMemo, useState } from 'react';
import type { ReactNode } from 'react';
import { api, setToken, setUnauthorizedHandler } from '../api/client';
import { deleteCookie, readCookie, writeCookie } from '../lib/cookies';
import type { Identity, Permission } from '../api/types';

const TOKEN_KEY = 'iot.token';
const TOKEN_COOKIE = 'iot_token';
const TOKEN_MAX_AGE = 365 * 24 * 3600;

interface AuthContextValue {
  identity: Identity | null;
  loading: boolean;
  login: (token: string, remember: boolean) => Promise<void>;
  logout: () => void;
  can: (permission: Permission) => boolean;
  canAny: (...permissions: Permission[]) => boolean;
}

const AuthContext = createContext<AuthContextValue | null>(null);

function storedToken(): string {
  try {
    const local = localStorage.getItem(TOKEN_KEY);
    if (local) return local;
  } catch {
    // localStorage может быть недоступен в приватном режиме
  }
  try {
    const session = sessionStorage.getItem(TOKEN_KEY);
    if (session) return session;
  } catch {
    // ignore
  }
  const cookie = readCookie(TOKEN_COOKIE);
  if (cookie) {
    try {
      localStorage.setItem(TOKEN_KEY, cookie);
    } catch {
      // ignore
    }
  }
  return cookie;
}

function storeToken(token: string, remember: boolean): void {
  if (remember) {
    localStorage.setItem(TOKEN_KEY, token);
    sessionStorage.removeItem(TOKEN_KEY);
    // Дублируем в cookie: некоторые мобильные браузеры чистят localStorage,
    // но сохраняют cookie. Ключ всё равно остаётся на сервере.
    writeCookie(TOKEN_COOKIE, token, TOKEN_MAX_AGE);
  } else {
    sessionStorage.setItem(TOKEN_KEY, token);
    localStorage.removeItem(TOKEN_KEY);
    deleteCookie(TOKEN_COOKIE);
  }
}

function clearStoredToken(): void {
  localStorage.removeItem(TOKEN_KEY);
  sessionStorage.removeItem(TOKEN_KEY);
  deleteCookie(TOKEN_COOKIE);
}

export function AuthProvider({ children }: { children: ReactNode }) {
  const [identity, setIdentity] = useState<Identity | null>(null);
  const [loading, setLoading] = useState(true);

  const clear = useCallback(() => {
    clearStoredToken();
    setToken('');
    setIdentity(null);
  }, []);

  useEffect(() => {
    setUnauthorizedHandler(clear);

    const token = storedToken();
    if (!token) {
      setLoading(false);
      return;
    }

    setToken(token);
    api.whoami()
      .then(setIdentity)
      .catch(() => clear())
      .finally(() => setLoading(false));

    return () => setUnauthorizedHandler(null);
  }, [clear]);

  const login = useCallback(async (token: string, remember: boolean) => {
    setToken(token);
    try {
      const next = await api.whoami();
      storeToken(token, remember);
      setIdentity(next);
    } catch (error) {
      clear();
      throw error;
    }
  }, [clear]);

  const can = useCallback((permission: Permission) => {
    if (!identity) return false;
    const perms = identity.perms.split(',').map(p => p.trim());
    return perms.includes('admin') || perms.includes(permission);
  }, [identity]);

  const canAny = useCallback((...permissions: Permission[]) => {
    return permissions.some(permission => can(permission));
  }, [can]);

  const value = useMemo<AuthContextValue>(() => ({
    identity,
    loading,
    login,
    logout: clear,
    can,
    canAny
  }), [identity, loading, login, clear, can, canAny]);

  return <AuthContext.Provider value={value}>{children}</AuthContext.Provider>;
}

export function useAuth(): AuthContextValue {
  const context = useContext(AuthContext);
  if (!context) {
    throw new Error('useAuth must be used inside AuthProvider');
  }
  return context;
}
