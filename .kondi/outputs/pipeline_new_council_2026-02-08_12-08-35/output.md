# Output

I have all the context needed. Here are all 6 files plus the integration diffs:

---

```filename: mcp-connect-mvp/src/components/neurosity/useNeurosityStream.ts
import { useEffect, useRef, useState } from 'react';
import { Neurosity } from '@neurosity/sdk';

// VITE_NEUROSITY_DEVICE_ID must be set in .env.local, e.g.:
// VITE_NEUROSITY_DEVICE_ID=your_device_id_here

export interface PowerBands {
  delta: number;
  theta: number;
  alpha: number;
  beta: number;
  gamma: number;
}

export interface NeurosityStreamState {
  status: 'idle' | 'connecting' | 'live' | 'error';
  error: string | null;
  powerBands: PowerBands | null;
  focus: number | null;
  calm: number | null;
}

export function useNeurosityStream(
  credentials: { email: string; password: string } | null
): NeurosityStreamState {
  const [state, setState] = useState<NeurosityStreamState>({
    status: 'idle',
    error: null,
    powerBands: null,
    focus: null,
    calm: null,
  });

  const powerBandsRef = useRef<PowerBands | null>(null);
  const focusRef = useRef<number | null>(null);
  const calmRef = useRef<number | null>(null);
  const dirtyRef = useRef(false);

  const neurosityRef = useRef<Neurosity | null>(null);
  const subsRef = useRef<{ unsubscribe: () => void }[]>([]);
  const rafRef = useRef<number | null>(null);
  const lastFlushRef = useRef<number>(0);

  useEffect(() => {
    if (!credentials) {
      setState({ status: 'idle', error: null, powerBands: null, focus: null, calm: null });
      return;
    }

    let cancelled = false;

    function startRaf() {
      function loop(now: number) {
        if (cancelled) return;
        rafRef.current = requestAnimationFrame(loop);
        if (dirtyRef.current && now - lastFlushRef.current >= 67) {
          lastFlushRef.current = now;
          dirtyRef.current = false;
          setState((prev) => ({
            ...prev,
            powerBands: powerBandsRef.current,
            focus: focusRef.current,
            calm: calmRef.current,
          }));
        }
      }
      rafRef.current = requestAnimationFrame(loop);
    }

    function cleanup() {
      cancelled = true;
      if (rafRef.current !== null) {
        cancelAnimationFrame(rafRef.current);
        rafRef.current = null;
      }
      subsRef.current.forEach((s) => s.unsubscribe());
      subsRef.current = [];
      if (neurosityRef.current) {
        neurosityRef.current.logout().catch(() => {});
        neurosityRef.current = null;
      }
    }

    async function connect() {
      try {
        setState((prev) => ({ ...prev, status: 'connecting', error: null }));

        const neurosity = new Neurosity({
          deviceId: import.meta.env.VITE_NEUROSITY_DEVICE_ID ?? '',
        });
        neurosityRef.current = neurosity;

        await neurosity.login(credentials);

        if (cancelled) return;

        const pbSub = neurosity.brainwaves('powerByBand').subscribe((reading: any) => {
          const data = reading?.data ?? reading;
          if (data) {
            powerBandsRef.current = {
              delta: Number(data.delta ?? 0),
              theta: Number(data.theta ?? 0),
              alpha: Number(data.alpha ?? 0),
              beta: Number(data.beta ?? 0),
              gamma: Number(data.gamma ?? 0),
            };
            dirtyRef.current = true;
          }
        });

        const focusSub = neurosity.focus().subscribe((reading: any) => {
          focusRef.current = Number(reading?.probability ?? 0);
          dirtyRef.current = true;
        });

        const calmSub = neurosity.calm().subscribe((reading: any) => {
          calmRef.current = Number(reading?.probability ?? 0);
          dirtyRef.current = true;
        });

        subsRef.current = [pbSub, focusSub, calmSub];

        if (cancelled) {
          cleanup();
          return;
        }

        setState((prev) => ({ ...prev, status: 'live' }));
        startRaf();
      } catch (err) {
        if (!cancelled) {
          setState((prev) => ({
            ...prev,
            status: 'error',
            error: err instanceof Error ? err.message : String(err),
          }));
        }
      }
    }

    connect();

    return cleanup;
  }, [credentials]);

  return state;
}
```

```filename: mcp-connect-mvp/src/components/neurosity/ConnectionStatus.tsx
import type { FC } from 'react';

interface ConnectionStatusProps {
  status: 'idle' | 'connecting' | 'live' | 'error';
}

const STATUS_LABELS: Record<ConnectionStatusProps['status'], string> = {
  idle: 'Not connected',
  connecting: 'Connecting…',
  live: 'Live',
  error: 'Error',
};

const STATUS_COLORS: Record<ConnectionStatusProps['status'], string> = {
  idle: '#666',
  connecting: '#f59e0b',
  live: '#10a37f',
  error: '#ef4444',
};

const ConnectionStatus: FC<ConnectionStatusProps> = ({ status }) => {
  return (
    <div className="connection-status">
      <span
        className={`dot ${status === 'live' ? 'dot--pulse' : ''}`}
        style={{ background: STATUS_COLORS[status] }}
      />
      <span className="status-label">{STATUS_LABELS[status]}</span>
    </div>
  );
};

export default ConnectionStatus;
```

```filename: mcp-connect-mvp/src/components/neurosity/PowerBandChart.tsx
import type { FC } from 'react';
import { BarChart, Bar, XAxis, YAxis, ResponsiveContainer, Cell } from 'recharts';

interface PowerBandChartProps {
  data: {
    delta: number;
    theta: number;
    alpha: number;
    beta: number;
    gamma: number;
  } | null;
}

const BANDS = ['delta', 'theta', 'alpha', 'beta', 'gamma'] as const;

const PowerBandChart: FC<PowerBandChartProps> = ({ data }) => {
  const chartData = BANDS.map((band) => ({
    name: band.charAt(0).toUpperCase() + band.slice(1),
    value: data ? data[band] : 0,
  }));

  return (
    <div className="power-band-chart">
      <div className="card-label">Power Bands</div>
      <ResponsiveContainer width="100%" height={200}>
        <BarChart data={chartData} margin={{ top: 8, right: 8, bottom: 0, left: -16 }}>
          <XAxis
            dataKey="name"
            tick={{ fill: '#999', fontSize: 12 }}
            axisLine={false}
            tickLine={false}
          />
          <YAxis
            domain={[0, 1]}
            tick={{ fill: '#999', fontSize: 11 }}
            axisLine={false}
            tickLine={false}
          />
          <Bar dataKey="value" radius={[4, 4, 0, 0]}>
            {chartData.map((_, i) => (
              <Cell key={i} fill="#6366f1" />
            ))}
          </Bar>
        </BarChart>
      </ResponsiveContainer>
    </div>
  );
};

export default PowerBandChart;
```

```filename: mcp-connect-mvp/src/components/neurosity/ScoreGauge.tsx
import type { FC } from 'react';

interface ScoreGaugeProps {
  label: string;
  value: number | null;
}

const ScoreGauge: FC<ScoreGaugeProps> = ({ label, value }) => {
  const pct = value !== null ? Math.round(value * 100) : null;

  return (
    <div className="score-gauge">
      <span className="gauge-label">{label}</span>
      <div className="gauge-track">
        <div
          className="gauge-fill"
          style={{ width: `${(value ?? 0) * 100}%` }}
        />
      </div>
      <span className="gauge-value">{pct !== null ? `${pct}%` : '--'}</span>
    </div>
  );
};

export default ScoreGauge;
```

```filename: mcp-connect-mvp/src/components/neurosity/NeurosityView.tsx
import { useState } from 'react';
import { useNeurosityStream } from './useNeurosityStream';
import ConnectionStatus from './ConnectionStatus';
import PowerBandChart from './PowerBandChart';
import ScoreGauge from './ScoreGauge';
import './NeurosityView.css';

export default function NeurosityView() {
  const [emailInput, setEmailInput] = useState('');
  const [passwordInput, setPasswordInput] = useState('');
  const [credentials, setCredentials] = useState<{ email: string; password: string } | null>(null);

  const { status, error, powerBands, focus, calm } = useNeurosityStream(credentials);

  function handleSubmit(e: React.FormEvent) {
    e.preventDefault();
    setCredentials({ email: emailInput, password: passwordInput });
  }

  function handleDisconnect() {
    setCredentials(null);
    setEmailInput('');
    setPasswordInput('');
  }

  return (
    <div className="neurosity-view">
      <div className="neurosity-container">
        <h1 className="neurosity-title">Neurosity Crown</h1>

        <ConnectionStatus status={status} />

        {status !== 'live' && (
          <div className="neurosity-card login-card">
            <form onSubmit={handleSubmit} className="login-form">
              <div className="form-group">
                <label className="form-label" htmlFor="neurosity-email">
                  Email
                </label>
                <input
                  id="neurosity-email"
                  className="form-input"
                  type="email"
                  value={emailInput}
                  onChange={(e) => setEmailInput(e.target.value)}
                  placeholder="you@example.com"
                  required
                  disabled={status === 'connecting'}
                />
              </div>
              <div className="form-group">
                <label className="form-label" htmlFor="neurosity-password">
                  Password
                </label>
                <input
                  id="neurosity-password"
                  className="form-input"
                  type="password"
                  value={passwordInput}
                  onChange={(e) => setPasswordInput(e.target.value)}
                  placeholder="••••••••"
                  required
                  disabled={status === 'connecting'}
                />
              </div>
              <button
                className="submit-btn"
                type="submit"
                disabled={status === 'connecting'}
              >
                {status === 'connecting' ? 'Connecting…' : 'Connect'}
              </button>
              {error && <div className="error-msg">{error}</div>}
            </form>
          </div>
        )}

        {status === 'live' && (
          <div className="dashboard">
            <div className="neurosity-card">
              <PowerBandChart data={powerBands} />
            </div>
            <div className="neurosity-card">
              <ScoreGauge label="Focus" value={focus} />
            </div>
            <div className="neurosity-card">
              <ScoreGauge label="Calm" value={calm} />
            </div>
            <button className="disconnect-btn" onClick={handleDisconnect}>
              Disconnect
            </button>
          </div>
        )}
      </div>
    </div>
  );
}
```

```filename: mcp-connect-mvp/src/components/neurosity/NeurosityView.css
.neurosity-view {
  flex: 1;
  background: #0a0a0a;
  overflow-y: auto;
  padding: 24px;
}

.neurosity-container {
  max-width: 600px;
  margin: 0 auto;
  display: flex;
  flex-direction: column;
  gap: 16px;
}

.neurosity-title {
  font-size: 20px;
  font-weight: 600;
  color: #e8e8e8;
  margin: 0 0 4px 0;
}

/* Connection status */
.connection-status {
  display: flex;
  align-items: center;
  gap: 8px;
}

.dot {
  width: 8px;
  height: 8px;
  border-radius: 50%;
  display: inline-block;
  flex-shrink: 0;
}

.dot--pulse {
  animation: dot-pulse 2s ease-in-out infinite;
}

@keyframes dot-pulse {
  0%, 100% { transform: scale(1.0); }
  50% { transform: scale(1.3); }
}

.status-label {
  font-size: 13px;
  color: #999;
}

/* Cards */
.neurosity-card {
  background: #141414;
  border: 1px solid #2a2a2a;
  border-radius: 8px;
  padding: 16px;
}

.login-card {
  margin-top: 8px;
}

/* Login form */
.login-form {
  display: flex;
  flex-direction: column;
  gap: 14px;
}

.form-group {
  display: flex;
  flex-direction: column;
  gap: 6px;
}

.form-label {
  font-size: 13px;
  color: #999;
}

.form-input {
  background: #1a1a1a;
  border: 1px solid #2a2a2a;
  border-radius: 6px;
  padding: 8px 12px;
  color: #e8e8e8;
  font-size: 14px;
  outline: none;
  transition: border-color 0.15s;
}

.form-input:focus {
  border-color: #6366f1;
}

.form-input:disabled {
  opacity: 0.5;
}

.submit-btn {
  background: #6366f1;
  color: #fff;
  border: none;
  border-radius: 6px;
  padding: 10px 20px;
  font-size: 14px;
  font-weight: 500;
  cursor: pointer;
  transition: opacity 0.15s;
  align-self: flex-start;
}

.submit-btn:hover:not(:disabled) {
  opacity: 0.85;
}

.submit-btn:disabled {
  opacity: 0.5;
  cursor: not-allowed;
}

.error-msg {
  color: #ef4444;
  font-size: 13px;
  padding: 8px 0 0 0;
}

/* Dashboard */
.dashboard {
  display: flex;
  flex-direction: column;
  gap: 12px;
}

/* Power band chart */
.power-band-chart .card-label {
  font-size: 12px;
  color: #999;
  text-transform: uppercase;
  letter-spacing: 0.05em;
  margin-bottom: 8px;
}

/* Score gauge */
.score-gauge {
  display: flex;
  align-items: center;
  gap: 12px;
}

.gauge-label {
  width: 80px;
  text-align: right;
  font-size: 13px;
  color: #999;
  flex-shrink: 0;
}

.gauge-track {
  flex: 1;
  height: 12px;
  background: #1a1a2e;
  border-radius: 6px;
  overflow: hidden;
}

.gauge-fill {
  height: 100%;
  background: #10a37f;
  border-radius: 6px;
  transition: width 0.3s ease;
}

.gauge-value {
  width: 60px;
  font-size: 13px;
  color: #e8e8e8;
  flex-shrink: 0;
}

/* Disconnect button */
.disconnect-btn {
  background: transparent;
  border: 1px solid #2a2a2a;
  border-radius: 6px;
  color: #999;
  padding: 8px 16px;
  font-size: 13px;
  cursor: pointer;
  align-self: flex-start;
  transition: border-color 0.15s, color 0.15s;
}

.disconnect-btn:hover {
  border-color: #ef4444;
  color: #ef4444;
}
```

---

**Integration diffs:**

```filename: mcp-connect-mvp/src/components/Sidebar.tsx (diff)
// Line 1 — add Brain to lucide-react imports:
import { Plus, Settings, ChevronDown, Check, Zap, MessageSquare, PanelLeftClose, PanelLeft, Workflow, Cpu, Users, AlertCircle, Server, Brain } from 'lucide-react';

// Line 11 — update AppView type:
export type AppView = 'chat' | 'settings' | 'pipelines' | 'providers' | 'services' | 'council' | 'neurosity';

// After line 187 (the council button), add:
      <button
        className={`nav-btn ${currentView === 'neurosity' ? 'active' : ''}`}
        onClick={() => onViewChange('neurosity')}
        title="Neurosity"
      >
        <Brain size={18} />
        {!collapsed && <span>Neurosity</span>}
      </button>
```

```filename: mcp-connect-mvp/src/App.tsx (diff)
// Add import near the top with other component imports:
import NeurosityView from './components/neurosity/NeurosityView';

// In the view cascade, replace:
        ) : currentView === 'providers' ? (
// with:
        ) : currentView === 'neurosity' ? (
          <NeurosityView />
        ) : currentView === 'providers' ? (
```

---

**Also create:**

```filename: mcp-connect-mvp/.env.local
VITE_NEUROSITY_DEVICE_ID=your_device_id_here
```

**Install:**
```bash
cd mcp-connect-mvp && npm install recharts @neurosity/sdk
```