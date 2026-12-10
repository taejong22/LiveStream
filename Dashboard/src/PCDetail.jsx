import { useState } from 'react';
import {
  Activity,
  ArrowDownUp,
  Bell,
  CheckCircle2,
  ChevronRight,
  Clock3,
  Cpu,
  Gauge,
  HardDrive,
  LayoutDashboard,
  List,
  Monitor,
  Network,
  RefreshCw,
  Settings,
  ShieldCheck,
  Thermometer,
  Wifi,
} from 'lucide-react';
import './PCDetail.css';

const statusLabels = {
  online: '온라인',
  warning: '경고',
  offline: '오프라인',
};

function DetailStatus({ status = 'online' }) {
  return (
    <span className={`pcd-status pcd-status-${status}`}>
      <i /> {statusLabels[status] || '온라인'}
    </span>
  );
}

function ProgressLine({ value, color = 'teal' }) {
  const safeValue = Math.max(0, Math.min(100, Number(value) || 0));
  return (
    <div className="pcd-progress-track">
      <span className={`pcd-progress-fill pcd-fill-${color}`} style={{ width: `${safeValue}%` }} />
    </div>
  );
}

function KeyValue({ label, value, mono = false, wide = false }) {
  return (
    <div className={`pcd-kv ${wide ? 'pcd-kv-wide' : ''}`}>
      <span>{label}</span>
      <strong className={mono ? 'pcd-mono' : ''}>{value}</strong>
    </div>
  );
}

function SideBar({ onBack }) {
  return (
    <aside className="pcd-sidebar">
      <button className="pcd-brand" onClick={onBack} aria-label="장비 현황으로 돌아가기">
        <span className="pcd-brand-icon">›_</span>
        <span className="pcd-brand-copy"><strong>livestream</strong><small>SEOUL · PROD</small></span>
      </button>

      <div className="pcd-side-label">모니터링</div>
      <nav className="pcd-nav" aria-label="모니터링 메뉴">
        <button className="pcd-nav-item active" onClick={onBack}><LayoutDashboard size={15} /><span>장비 현황</span><b>24</b></button>
        <button className="pcd-nav-item" type="button"><List size={15} /><span>이벤트 로그</span></button>
        <button className="pcd-nav-item" type="button"><Bell size={15} /><span>알림 규칙</span></button>
      </nav>

      <div className="pcd-side-label pcd-sites-label">SITES</div>
      <div className="pcd-site-list">
        <button className="pcd-site active" onClick={onBack}><i className="green" /><span>911 실습실</span><b>16</b></button>
        <button className="pcd-site" type="button"><i className="amber" /><span>918 실습실</span><b>6</b></button>
        <button className="pcd-site" type="button"><i className="red" /><span>916 실습실</span><b>2</b></button>
      </div>

      <div className="pcd-sidebar-bottom">
        <div className="pcd-agent-card">
          <span>수집 에이전트</span><strong><i /> 정상</strong>
          <small>v2.8.4 · 2초 전 동기화</small>
        </div>
        <div className="pcd-admin-row">
          <span className="pcd-admin-avatar">OP</span>
          <span className="pcd-admin-copy"><strong>운영 관리자</strong><small>관리자 권한</small></span>
          <Settings size={14} />
        </div>
      </div>
    </aside>
  );
}

export default function PCDetail({ device, onBack }) {
  const [refreshing, setRefreshing] = useState(false);
  const [updated, setUpdated] = useState(false);

  const status = device?.status || 'online';
  const cpu = Number.isFinite(Number(device?.cpu)) ? Number(device.cpu) : 24.8;
  const memory = Number.isFinite(Number(device?.memory)) ? Number(device.memory) : 37.5;
  const disk = Number.isFinite(Number(device?.disk)) ? Number(device.disk) : 42.1;
  const deviceName = device?.name || 'LAB-911-07';
  const deviceIp = device?.ip || '192.168.91.107';
  const osName = device?.os || 'Windows 11 Pro 23H2 (22631.4317)';
  const isOffline = status === 'offline';
  const rtt = isOffline ? '—' : '3.2';
  const totalMemory = 32768;
  const usedMemory = Math.round((totalMemory * memory) / 100).toLocaleString('en-US');
  const freeMemory = (totalMemory - Math.round((totalMemory * memory) / 100)).toLocaleString('en-US');
  const temp = typeof device?.temperature === 'number' ? `${device.temperature}°C` : '—';
  const lastSeen = device?.lastSeen || '방금 전';
  const osDisplay = /Window11/i.test(osName)
    ? 'Windows 11 Pro 23H2 (22631.4317)'
    : /Window10/i.test(osName)
      ? 'Windows 10 Pro 22H2 (19045.4894)'
      : osName;

  const refreshMetrics = () => {
    setRefreshing(true);
    setUpdated(false);
    window.setTimeout(() => {
      setRefreshing(false);
      setUpdated(true);
    }, 650);
  };

  return (
    <div className="pcd-shell">
      <div className="pcd-layout">
        <SideBar onBack={onBack} />
        <main className="pcd-main">
          <div className="pcd-breadcrumbs">
            <button onClick={onBack}>장비 현황</button><ChevronRight size={12} />
            <button onClick={onBack}>911 실습실</button><ChevronRight size={12} />
            <span>PC 상세정보</span>
          </div>

          <header className="pcd-header">
            <div className="pcd-title-wrap">
              <div className="pcd-computer-icon"><Monitor size={21} strokeWidth={1.6} /></div>
              <div className="pcd-heading-copy">
                <div className="pcd-title-row"><h1>{deviceName}</h1><DetailStatus status={status} /></div>
                <p>911 실습실의 PC 사양과 최신 성능 데이터를 확인합니다.</p>
              </div>
            </div>
            <button className="pcd-refresh-button" onClick={refreshMetrics}>
              <RefreshCw size={13} className={refreshing ? 'pcd-spinning' : ''} />
              {refreshing ? '갱신 중' : '새로고침'}
            </button>
          </header>

          <div className="pcd-last-check"><Clock3 size={12} /><span>마지막 점검&nbsp; 2026.10.23 14:32:32 KST</span><i>·</i><span>갱신 주기 30초</span>{updated && <em>방금 갱신됨</em>}</div>

          <section className="pcd-overview-grid" aria-label="주요 성능 지표">
            <article className="pcd-overview-card">
              <div className="pcd-card-label"><span>CPU 사용률</span><b className={cpu >= 90 ? 'warning' : ''}>정상</b></div>
              <div className="pcd-big-number">{cpu.toFixed(1)}<small>%</small></div>
              <ProgressLine value={cpu} color={cpu >= 90 ? 'red' : 'teal'} />
              <p>논리 프로세서 24개</p>
            </article>
            <article className="pcd-overview-card">
              <div className="pcd-card-label"><span>RAM 사용률</span><b className={memory >= 90 ? 'warning' : ''}>정상</b></div>
              <div className="pcd-big-number">{memory.toFixed(1)}<small>%</small></div>
              <ProgressLine value={memory} color={memory >= 90 ? 'amber' : 'teal'} />
              <p>{usedMemory} / 32,768 MB 사용 중</p>
            </article>
            <article className="pcd-overview-card">
              <div className="pcd-card-label"><span>디스크 사용률</span><b className={disk >= 90 ? 'warning' : ''}>정상</b></div>
              <div className="pcd-big-number">{disk.toFixed(1)}<small>%</small></div>
              <ProgressLine value={disk} color={disk >= 90 ? 'red' : 'teal'} />
              <p>SSD · 전체 1,000,000 MB</p>
            </article>
            <article className="pcd-overview-card">
              <div className="pcd-card-label"><span>네트워크 응답 시간 · RTT</span><b className={isOffline ? 'danger' : ''}>{isOffline ? '연결 끊김' : '정상'}</b></div>
              <div className="pcd-big-number">{rtt}<small>{isOffline ? '' : ' ms'}</small></div>
              <ProgressLine value={isOffline ? 0 : 32} color={isOffline ? 'red' : 'teal'} />
              <p>미터링 호스트 · 패킷 손실 {isOffline ? '—' : '0.0%'}</p>
            </article>
          </section>

          <section className="pcd-info-section">
            <div className="pcd-section-heading"><h2>기본 PC 정보</h2><p>장치 식별 정보와 하드웨어, 네트워크 구성을 확인합니다.</p></div>
            <div className="pcd-info-grid">
              <article className="pcd-info-card">
                <h3><Monitor size={14} /> 장치 및 시스템</h3>
                <div className="pcd-kv-grid">
                  <KeyValue label="PC 이름" value={deviceName} />
                  <KeyValue label="PC 소속그룹" value="911 실습실" />
                  <KeyValue label="PC 식별자" value={`PC-911-${deviceName.replace(/\D/g, '').slice(-3).padStart(3, '0')}`} />
                  <KeyValue label="운영체제" value={osDisplay} />
                  <KeyValue label="CPU 모델" value="Intel Core i7-13700" />
                  <KeyValue label="논리 프로세서 수 (CPU 스레드 수)" value="24개" />
                  <KeyValue label="전체 메모리 (MB)" value="32,768 MB" />
                  <KeyValue label="전체 디스크 용량 (MB) / 유형" value="1,000,000 MB · SSD (NVMe)" />
                </div>
              </article>
              <article className="pcd-info-card">
                <h3><Network size={14} /> 네트워크 설정</h3>
                <div className="pcd-kv-grid">
                  <KeyValue label="IP 주소" value={deviceIp} mono />
                  <KeyValue label="MAC 주소" value="70:85:C2:4A:91:07" mono />
                  <KeyValue label="네트워크 인터페이스" value="이더넷 · Intel I219-V" />
                  <KeyValue label="링크 속도" value="1,000 Mbps" mono />
                  <KeyValue label="게이트웨이" value="192.168.91.1" mono />
                  <KeyValue label="DNS 서버" value="168.126.63.1 / 1.1.1.1" mono />
                  <KeyValue label="마지막 정상 시각" value={`2026.10.23 14:32:32 KST`} mono wide />
                </div>
              </article>
            </div>
          </section>

          <section className="pcd-performance-section">
            <div className="pcd-section-heading pcd-heading-with-note"><div><h2>성능 측정 데이터</h2><p>선택한 PC에서 수집한 최신 측정값입니다.</p></div><span>30초 간격 수집</span></div>
            <div className="pcd-collector-strip">
              <div><span>성능 측정 데이터 식별자</span><strong className="pcd-mono">MET-20261023-143230-91107</strong></div>
              <div><span>PC 식별자</span><strong className="pcd-mono">PC-911-007</strong></div>
              <div><span>Metric 측정 시각</span><strong className="pcd-mono">2026.10.23 14:32:30 KST</strong></div>
              <div className="pcd-collector-foot"><span>저장 정책</span><strong>최근 수집값</strong><p>30초 수집 주기로 CPU, 메모리, 디스크 성능 상태를 저장</p></div>
            </div>

            <div className="pcd-metric-grid">
              <article className="pcd-metric-card">
                <div className="pcd-metric-heading"><h3><Cpu size={13} /> CPU 사용률</h3><span>현재 측정값</span></div>
                <div className="pcd-metric-value">{cpu.toFixed(1)}<small>%</small></div>
                <ProgressLine value={cpu} color={cpu >= 90 ? 'red' : 'teal'} />
                <div className="pcd-detail-pairs"><span>부팅 후 경과 시간 (초)</span><strong>93,784 s</strong><span>경과 시간 환산</span><strong>1일 2시간 3분 4초</strong></div>
              </article>
              <article className="pcd-metric-card">
                <div className="pcd-metric-heading"><h3><Activity size={13} /> RAM 사용률</h3><span>현재 측정값</span></div>
                <div className="pcd-metric-value">{memory.toFixed(1)}<small>%</small></div>
                <ProgressLine value={memory} color={memory >= 90 ? 'amber' : 'teal'} />
                <div className="pcd-detail-pairs"><span>사용 중 RAM (MB)</span><strong>{usedMemory} MB</strong><span>사용 가능 RAM (MB)</span><strong>{freeMemory} MB</strong></div>
              </article>
              <article className="pcd-metric-card">
                <div className="pcd-metric-heading"><h3><HardDrive size={13} /> 디스크 사용률</h3><span>현재 측정값</span></div>
                <div className="pcd-metric-value">{disk.toFixed(1)}<small>%</small></div>
                <ProgressLine value={disk} color={disk >= 90 ? 'red' : 'teal'} />
                <div className="pcd-detail-pairs"><span>디스크 읽기량 (MB/s)</span><strong>{device?.down || '18.4'} MB/s</strong><span>디스크 쓰기량 (MB/s)</span><strong>{device?.up || '4.2'} MB/s</strong></div>
              </article>
            </div>
          </section>

          <section className="pcd-network-card">
            <div className="pcd-network-heading"><h3><Activity size={14} /> 네트워크 성능</h3><span className={isOffline ? 'pcd-connection offline' : 'pcd-connection'}><i /> {isOffline ? '연결 끊김' : '연결됨'}</span></div>
            <div className="pcd-network-metrics">
              <div><span>응답 시간 · RTT</span><strong>{rtt}<small>{isOffline ? '' : ' ms'}</small></strong><em>패킷 왕복 시간</em></div>
              <div><span>RTT 변동량 (지터)</span><strong>{isOffline ? '—' : '0.8'}<small>{isOffline ? '' : ' ms'}</small></strong><em>응답 시간의 변동 폭</em></div>
              <div><span>패킷 손실률</span><strong>{isOffline ? '—' : '0.0'}<small>{isOffline ? '' : ' %'}</small></strong><em>전송 중 손실된 패킷 비율</em></div>
              <div><span>수신량</span><strong>{isOffline ? '0.0' : device?.down || '128.6'}<small> KB/s</small></strong><em>PC에서 외부로부터 수신</em></div>
              <div><span>송신량</span><strong>{isOffline ? '0.0' : device?.up || '1,024.8'}<small> KB/s</small></strong><em>외부에서 PC로 송신</em></div>
            </div>
            <div className="pcd-network-note"><ShieldCheck size={12} /><span>RTT는 패킷 송신 후 응답 수신까지의 시간입니다. 측정 대상: 게이트웨이 192.168.91.1</span></div>
          </section>

          <section className="pcd-log-grid">
            <article className="pcd-log-card"><h3>이상탐지로그</h3><div><Activity size={13} /><span>추후 개발 예정</span></div></article>
            <article className="pcd-log-card"><h3>성능기록로그</h3><div><Activity size={13} /><span>추후 개발 예정</span></div></article>
          </section>

          <footer className="pcd-footer"><span>livestream · PC 모니터링</span><span>모든 시간은 한국 표준시(KST) 기준입니다.</span></footer>
        </main>
      </div>
    </div>
  );
}
