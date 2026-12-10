import { useMemo, useState } from 'react';
import {
  Activity,
  AlertTriangle,
  ArrowDownUp,
  Bell,
  CheckCircle2,
  ChevronDown,
  ChevronLeft,
  ChevronRight,
  Clock3,
  Download,
  Gauge,
  LayoutDashboard,
  List,
  MapPin,
  Monitor,
  MoreHorizontal,
  RefreshCw,
  Search,
  Settings,
  ShieldCheck,
  SlidersHorizontal,
  Thermometer,
  XCircle,
} from 'lucide-react';
import './app.css';
import PCDetail from './PCDetail';

const initialDevices = [
  {
    name: 'OPS-WS-01', os: 'Window10', ip: '10.20.1.18', status: 'online',
    cpu: 32, memory: 58, disk: 44, temperature: 54, down: '18.4', up: '4.2', lastSeen: '방금 전',
  },
  {
    name: 'RENDER-07', os: 'Mac Studio M2 Ultra', ip: '10.24.8.107', status: 'warning',
    cpu: 94, memory: 87, disk: 71, temperature: 89, down: '124.8', up: '38.1', lastSeen: '8초 전',
    alert: 'CPU 과부하 · 온도 임계치 초과',
  },
  {
    name: 'DB-NODE-02', os: 'Window11', ip: '10.20.4.22', status: 'online',
    cpu: 41, memory: 72, disk: 63, temperature: 61, down: '82.3', up: '76.5', lastSeen: '4초 전',
  },
  {
    name: 'DESIGN-14', os: 'MacBook Pro 16', ip: '10.24.3.64', status: 'warning',
    cpu: 67, memory: 91, disk: 84, temperature: 74, down: '42.7', up: '6.8', lastSeen: '12초 전',
    alert: '메모리 90% 이상 · 디스크 여유 16%',
  },
  {
    name: 'KIOSK-B2-03', os: 'Intel NUC 13 Pro', ip: '10.20.9.33', status: 'offline',
    cpu: 0, memory: 0, disk: 38, temperature: '—', down: '0.0', up: '0.0', lastSeen: '7분 전',
    alert: '에이전트 응답 없음 · 연결 확인 필요',
  },
  {
    name: 'BUILD-AGENT-04', os: 'Window10', ip: '10.20.4.44', status: 'online',
    cpu: 76, memory: 64, disk: 56, temperature: 68, down: '96.2', up: '14.7', lastSeen: '2초 전',
  },
  {
    name: 'FILE-SRV-01', os: 'Window11', ip: '10.20.4.11', status: 'online',
    cpu: 28, memory: 46, disk: 78, temperature: 57, down: '211.4', up: '187.2', lastSeen: '5초 전',
  },
  {
    name: 'QA-LAB-08', os: 'Lenovo P360 Ultra', ip: '10.24.6.88', status: 'warning',
    cpu: 52, memory: 79, disk: 93, temperature: 66, down: '31.6', up: '8.3', lastSeen: '9초 전',
    alert: '디스크 사용률 90% 초과 · 정리 필요',
  },
  {
    name: 'OPS-LAPTOP-06', os: 'Window11', ip: '172.18.12.6', status: 'online',
    cpu: 18, memory: 42, disk: 31, temperature: 49, down: '12.8', up: '3.1', lastSeen: '11초 전',
  },
];

const extraNames = [
  'LAB-PC-10', 'LAB-PC-11', 'LAB-PC-12', 'OPS-WS-05', 'OPS-WS-06',
  'DEV-NODE-03', 'DEV-NODE-04', 'CLASS-PC-16', 'CLASS-PC-17', 'CLASS-PC-18',
  'STORAGE-02', 'PRINT-SRV-01', 'QA-LAB-09', 'OPS-LAPTOP-08', 'LAB-PC-23',
];

const extraDevices = extraNames.map((name, index) => ({
  name,
  os: index % 3 === 0 ? 'Window11' : index % 3 === 1 ? 'Window10' : 'Ubuntu 24.04',
  ip: `10.20.${index + 2}.${30 + index}`,
  status: 'online',
  cpu: [21, 34, 47, 58, 26][index % 5],
  memory: [43, 56, 62, 48, 71][index % 5],
  disk: [39, 61, 54, 72, 46][index % 5],
  temperature: [48, 55, 62, 59, 51][index % 5],
  down: ['21.4', '15.8', '44.2', '8.7', '63.1'][index % 5],
  up: ['5.2', '3.4', '18.6', '2.1', '12.8'][index % 5],
  lastSeen: `${index + 2}초 전`,
}));

const devices = [...initialDevices, ...extraDevices];

const statusText = {
  online: '온라인',
  warning: '경고',
  offline: '오프라인',
};

function MetricBar({ label, value }) {
  const barTone = value >= 90 ? 'critical' : value >= 80 ? 'warning' : 'normal';
  return (
    <div className="metric-bar-item">
      <div className="metric-bar-label">
        <span>{label}</span>
        <span className={`metric-value ${barTone}`}>{value}%</span>
      </div>
      <div className="bar-track">
        <div className={`bar-fill ${barTone}`} style={{ width: `${Math.min(value, 100)}%` }} />
      </div>
    </div>
  );
}

function DeviceCard({ device, onOpen }) {
  const isOffline = device.status === 'offline';
  const displayTemp = typeof device.temperature === 'number' ? `${device.temperature}°C` : device.temperature;

  return (
    <article
      className={`device-card ${device.status}`}
      role="button"
      tabIndex={0}
      aria-label={`${device.name} 상세 정보 보기`}
      onClick={onOpen}
      onKeyDown={(event) => {
        if (event.target === event.currentTarget && (event.key === 'Enter' || event.key === ' ')) {
          event.preventDefault();
          onOpen();
        }
      }}
    >
      <div className="device-card-header">
        <div className="device-icon"><Monitor size={19} strokeWidth={1.7} /></div>
        <div className="device-heading">
          <h3>{device.name}</h3>
          <p>{device.os} · {device.ip}</p>
        </div>
        <span className={`status-pill ${device.status}`}>
          <span className="status-dot" />{statusText[device.status]}
        </span>
      </div>

      <div className={`device-alert ${device.alert ? 'has-alert' : ''} ${device.status}`}>
        {device.status === 'online' ? (
          <ShieldCheck size={13} />
        ) : device.status === 'warning' ? (
          <AlertTriangle size={13} />
        ) : (
          <Activity size={13} />
        )}
        <span>{device.alert || '감지된 이상 없음'}</span>
      </div>

      <div className="device-metrics">
        <MetricBar label="CPU" value={device.cpu} />
        <MetricBar label="메모리" value={device.memory} />
        <MetricBar label="디스크" value={device.disk} />
      </div>

      <div className="device-detail-grid">
        <div className="detail-item temperature-detail">
          <Thermometer size={14} />
          <div>
            <span className="detail-label">온도</span>
            <strong className={typeof device.temperature === 'number' && device.temperature >= 80 ? 'critical-text' : ''}>{displayTemp}</strong>
          </div>
        </div>
        <div className="detail-item network-detail">
          <ArrowDownUp size={14} />
          <div>
            <span className="detail-label">네트워크 Mbps</span>
            <strong>↓{device.down} ↑{device.up}</strong>
          </div>
        </div>
        <div className="detail-item last-seen-detail">
          <div>
            <span className="detail-label">마지막 확인</span>
            <strong className={isOffline ? 'critical-text' : ''}>{device.lastSeen}</strong>
          </div>
        </div>
      </div>

      <div className="device-card-footer">
        <span><MapPin size={13} /> 911 실습실</span>
        <button className="more-button" aria-label={`${device.name} 메뉴`} onClick={(event) => event.stopPropagation()}><MoreHorizontal size={17} /></button>
      </div>
    </article>
  );
}

export default function App() {
  const [searchText, setSearchText] = useState('');
  const [statusFilter, setStatusFilter] = useState('all');
  const [issueOnly, setIssueOnly] = useState(false);
  const [sortBy, setSortBy] = useState('severity');
  const [currentPage, setCurrentPage] = useState(1);
  const [refreshing, setRefreshing] = useState(false);
  const [activeNav, setActiveNav] = useState('장비 현황');
  const [showReport, setShowReport] = useState(false);
  const [selectedDevice, setSelectedDevice] = useState(null);
  const pageSize = 9;

  const filteredDevices = useMemo(() => {
    const keyword = searchText.trim().toLowerCase();
    let result = devices.filter((device) => {
      const matchesSearch = !keyword || `${device.name} ${device.ip} 911 실습실 ${device.os}`.toLowerCase().includes(keyword);
      const matchesStatus = statusFilter === 'all' || device.status === statusFilter;
      const matchesIssue = !issueOnly || device.status !== 'online';
      return matchesSearch && matchesStatus && matchesIssue;
    });

    if (sortBy === 'severity') {
      const rank = { offline: 0, warning: 1, online: 2 };
      result = [...result].sort((a, b) => rank[a.status] - rank[b.status] || Math.max(b.cpu, b.memory, b.disk) - Math.max(a.cpu, a.memory, a.disk));
    } else if (sortBy === 'cpu') {
      result = [...result].sort((a, b) => b.cpu - a.cpu);
    } else if (sortBy === 'name') {
      result = [...result].sort((a, b) => a.name.localeCompare(b.name));
    }
    return result;
  }, [searchText, statusFilter, issueOnly, sortBy]);

  const pageCount = Math.max(1, Math.ceil(filteredDevices.length / pageSize));
  const safePage = Math.min(currentPage, pageCount);
  const visibleDevices = filteredDevices.slice((safePage - 1) * pageSize, safePage * pageSize);
  const firstItem = filteredDevices.length ? (safePage - 1) * pageSize + 1 : 0;
  const lastItem = Math.min(safePage * pageSize, filteredDevices.length);

  const handleRefresh = () => {
    setRefreshing(true);
    window.setTimeout(() => setRefreshing(false), 700);
  };

  const handleSearch = (value) => {
    setSearchText(value);
    setCurrentPage(1);
  };

  const resetFilters = () => {
    setSearchText('');
    setStatusFilter('all');
    setIssueOnly(false);
    setSortBy('severity');
    setCurrentPage(1);
  };

  if (selectedDevice) {
    return <PCDetail device={selectedDevice} onBack={() => setSelectedDevice(null)} />;
  }

  return (
    <div className="page-shell">
      <div className="dashboard">
        <aside className="sidebar">
          <div className="brand-row">
            <div className="brand-mark"><span>›_</span></div>
            <span className="brand-name">live stream</span>
          </div>

          <div className="side-section-label">MONITORING</div>
          <nav className="side-nav" aria-label="모니터링 메뉴">
            <button className={`nav-item ${activeNav === '장비 현황' ? 'active' : ''}`} onClick={() => setActiveNav('장비 현황')}>
              <LayoutDashboard size={17} /><span>장비 현황</span><b>24</b>
            </button>
            <button className={`nav-item ${activeNav === '이벤트 로그' ? 'active' : ''}`} onClick={() => setActiveNav('이벤트 로그')}>
              <List size={17} /><span>이벤트 로그</span>
            </button>
            <button className={`nav-item ${activeNav === '알림 규칙' ? 'active' : ''}`} onClick={() => setActiveNav('알림 규칙')}>
              <Bell size={17} /><span>알림 규칙</span>
            </button>
          </nav>

          <div className="side-section-label sites-label">SITES</div>
          <div className="site-list">
            <button className="site-item selected" onClick={resetFilters}><span className="site-dot green" /> <span>911 실습실</span><b>16</b></button>
            <button className="site-item" onClick={() => { handleSearch(''); setActiveNav('장비 현황'); }}><span className="site-dot amber" /> <span>918 실습실</span><b>6</b></button>
            <button className="site-item" onClick={() => { handleSearch(''); setActiveNav('장비 현황'); }}><span className="site-dot red" /> <span>916 실습실</span><b>2</b></button>
          </div>

          <div className="sidebar-bottom">
            <div className="sync-card">
              <div className="sync-title">수집 에이전트 <span><i /> 정상</span></div>
              <p>v2.8.4 · 12초 전 동기화</p>
            </div>
            <div className="user-row">
              <div className="avatar">OP</div>
              <div className="user-info"><strong>운영 관리자</strong><span>관리자 권한</span></div>
              <button className="settings-button" aria-label="설정"><Settings size={16} /></button>
            </div>
          </div>
        </aside>

        <main className="main-content">
          <header className="main-header">
            <div className="heading-copy">
              <div className="title-line">
                <h1>911 실습실 장비 현황</h1>
                <span className="live-badge"><i /> LIVE</span>
              </div>
              <p>모든 컴퓨터의 실시간 상태와 리소스 사용량을 한눈에 확인합니다.</p>
              <div className="last-sync"><Clock3 size={12} /><span>마지막 전체 동기화&nbsp; 2026.10.02 16:21:32 KST</span><span className="sync-divider">·</span><span>갱신 주기 30초</span></div>
            </div>
            <div className="header-actions">
              <button className="report-button" onClick={() => setShowReport((value) => !value)}><Download size={14} /> 보고서</button>
              <button className="refresh-button" onClick={handleRefresh}><RefreshCw size={14} className={refreshing ? 'spinning' : ''} /> {refreshing ? '갱신 중' : '새로고침'}</button>
            </div>
          </header>

          {showReport && (
            <div className="report-notice">
              <span><CheckCircle2 size={15} /> 보고서 미리보기: 장비 24대 · 온라인 20대 · 확인 필요 4대</span>
              <button onClick={() => setShowReport(false)} aria-label="보고서 알림 닫기">닫기</button>
            </div>
          )}

          {activeNav !== '장비 현황' && (
            <div className="section-notice">
              <span>{activeNav} 화면 미리보기</span>
              <p>현재는 장비 현황 대시보드 UI를 확인할 수 있도록 샘플 화면을 표시하고 있습니다.</p>
            </div>
          )}

          <section className="summary-grid" aria-label="장비 요약">
            <div className="summary-card">
              <div className="summary-top"><span>전체 장비</span><span className="summary-icon"><Monitor size={15} /></span></div>
              <div className="summary-value">24 <small>911 실습실</small></div>
            </div>
            <div className="summary-card">
              <div className="summary-top"><span>온라인</span><span className="summary-icon green"><CheckCircle2 size={15} /></span></div>
              <div className="summary-value">20 <small>83.3%</small></div>
            </div>
            <div className="summary-card warning-summary">
              <div className="summary-top"><span>경고</span><span className="summary-icon amber"><AlertTriangle size={15} /></span></div>
              <div className="summary-value amber-text">3 <small>확인 필요</small></div>
            </div>
            <div className="summary-card offline-summary">
              <div className="summary-top"><span>오프라인</span><span className="summary-icon red"><XCircle size={15} /></span></div>
              <div className="summary-value red-text">1 <small>7분 경과</small></div>
            </div>
            <div className="summary-card">
              <div className="summary-top"><span>평균 가동률</span><span className="summary-icon teal"><Gauge size={15} /></span></div>
              <div className="summary-value">99.2<small>% · 최근 24h</small></div>
            </div>
          </section>

          <section className="toolbar" aria-label="장비 검색 및 필터">
            <label className="search-box">
              <Search size={15} />
              <input value={searchText} onChange={(event) => handleSearch(event.target.value)} placeholder="이름, IP, 위치 검색" />
              <kbd>⌘K</kbd>
            </label>
            <label className="select-wrap status-select">
              <SlidersHorizontal size={14} />
              <select value={statusFilter} onChange={(event) => { setStatusFilter(event.target.value); setCurrentPage(1); }} aria-label="상태 필터">
                <option value="all">모든 상태</option>
                <option value="online">온라인</option>
                <option value="warning">경고</option>
                <option value="offline">오프라인</option>
              </select>
              <ChevronDown size={13} />
            </label>
            <button className={`issue-filter ${issueOnly ? 'selected' : ''}`} onClick={() => { setIssueOnly((value) => !value); setCurrentPage(1); }}>
              <i /> 이상 장비 4
            </button>
            <label className="select-wrap sort-select">
              <ArrowDownUp size={14} />
              <select value={sortBy} onChange={(event) => { setSortBy(event.target.value); setCurrentPage(1); }} aria-label="정렬 기준">
                <option value="severity">심각도 높은 순</option>
                <option value="cpu">CPU 사용률 순</option>
                <option value="name">이름순</option>
              </select>
              <ChevronDown size={13} />
            </label>
          </section>

          <section className="device-grid" aria-label="장비 목록">
            {visibleDevices.length > 0 ? visibleDevices.map((device) => <DeviceCard key={device.name} device={device} onOpen={() => setSelectedDevice(device)} />) : (
              <div className="empty-state">
                <Search size={25} />
                <strong>검색 결과가 없습니다.</strong>
                <span>검색어 또는 필터를 변경해 보세요.</span>
                <button onClick={resetFilters}>필터 초기화</button>
              </div>
            )}
          </section>

          <footer className="content-footer">
            <span>{filteredDevices.length}대 중 {firstItem}–{lastItem} 표시 · 실시간 수집 활성</span>
            <div className="pagination" aria-label="페이지 이동">
              <button aria-label="이전 페이지" disabled={safePage <= 1} onClick={() => setCurrentPage((page) => Math.max(1, page - 1))}><ChevronLeft size={15} /></button>
              {Array.from({ length: pageCount }, (_, index) => index + 1).slice(0, 5).map((page) => (
                <button key={page} className={safePage === page ? 'current' : ''} onClick={() => setCurrentPage(page)}>{page}</button>
              ))}
              {pageCount > 5 && <span className="page-ellipsis">…</span>}
              <button aria-label="다음 페이지" disabled={safePage >= pageCount} onClick={() => setCurrentPage((page) => Math.min(pageCount, page + 1))}><ChevronRight size={15} /></button>
            </div>
          </footer>
        </main>
      </div>
    </div>
  );
}
