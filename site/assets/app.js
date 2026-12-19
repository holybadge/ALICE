// ALICE Documentation — Shared Client Logic
(function () {
const LANG_KEY = 'alice-docs-lang';
const THEME_KEY = 'alice-docs-theme';

function detectInitialLang() {
  const params = new URLSearchParams(window.location.search);
  const queryLang = params.get('lang');
  if (queryLang === 'en' || queryLang === 'zh') {
    return queryLang;
  }
  try {
    const saved = localStorage.getItem(LANG_KEY);
    if (saved === 'en' || saved === 'zh') {
      return saved;
    }
  } catch (_) {
    // Ignore storage access restrictions
  }
  const navLang = (navigator.language || 'en').toLowerCase();
  return navLang.startsWith('zh') ? 'zh' : 'en';
}

function detectInitialTheme() {
  try {
    const saved = localStorage.getItem(THEME_KEY);
    if (saved === 'dark') {
      return 'dark';
    }
  } catch (_) {
    // Ignore storage access restrictions
  }
  // Paper light theme (#f5f0e8) is the signature default
  return 'light';
}

function copyLabel(lang, state = 'idle') {
  if (lang === 'zh') {
    if (state === 'copied') return '[ 已复制 ]';
    if (state === 'failed') return '[ 失败 ]';
    return '[ 复制 ]';
  }
  if (state === 'copied') return '[ COPIED ]';
  if (state === 'failed') return '[ FAILED ]';
  return '[ COPY ]';
}

function applyLang(lang, persist = true) {
  const normalized = lang === 'zh' ? 'zh' : 'en';
  const html = document.documentElement;
  html.setAttribute('data-lang', normalized);
  html.setAttribute('lang', normalized === 'zh' ? 'zh-CN' : 'en');

  if (persist) {
    try {
      localStorage.setItem(LANG_KEY, normalized);
    } catch (_) {
      // Ignore storage access restrictions
    }
  }

  // Update page title & meta description
  const titleAttr = normalized === 'zh' ? 'data-title-zh' : 'data-title-en';
  const descAttr = normalized === 'zh' ? 'data-desc-zh' : 'data-desc-en';
  const newTitle = document.body.getAttribute(titleAttr);
  if (newTitle) {
    document.title = newTitle;
  }
  const newDesc = document.body.getAttribute(descAttr);
  const metaDesc = document.querySelector('meta[name="description"]');
  if (newDesc && metaDesc) {
    metaDesc.setAttribute('content', newDesc);
  }

  // Update localized attributes
  document.querySelectorAll('[data-en-placeholder]').forEach((el) => {
    const val = el.getAttribute(
      normalized === 'zh' ? 'data-zh-placeholder' : 'data-en-placeholder'
    );
    if (val !== null) el.setAttribute('placeholder', val);
  });

  document.querySelectorAll('[data-en-aria]').forEach((el) => {
    const val = el.getAttribute(
      normalized === 'zh' ? 'data-zh-aria' : 'data-en-aria'
    );
    if (val !== null) el.setAttribute('aria-label', val);
  });

  document.querySelectorAll('[data-en-title]').forEach((el) => {
    const val = el.getAttribute(
      normalized === 'zh' ? 'data-zh-title' : 'data-en-title'
    );
    if (val !== null) el.setAttribute('title', val);
  });

  // Update language toggle buttons
  document.querySelectorAll('[data-set-lang]').forEach((btn) => {
    const isActive = btn.getAttribute('data-set-lang') === normalized;
    btn.classList.toggle('active', isActive);
    btn.setAttribute('aria-pressed', String(isActive));
  });

  // Update copy button labels
  document.querySelectorAll('.copy-btn, .bracket-copy-btn').forEach((btn) => {
    if (!btn.classList.contains('copied')) {
      btn.textContent = copyLabel(normalized, 'idle');
    }
  });

  document.dispatchEvent(
    new CustomEvent('alice:langchange', { detail: { lang: normalized } })
  );
}

function applyTheme(theme, persist = true) {
  const normalized = theme === 'dark' ? 'dark' : 'light';
  document.documentElement.setAttribute('data-theme', normalized);
  if (persist) {
    try {
      localStorage.setItem(THEME_KEY, normalized);
    } catch (_) {
      // Ignore storage access restrictions
    }
  }
}

function setupControls() {
  document.querySelectorAll('[data-set-lang]').forEach((btn) => {
    btn.addEventListener('click', () => {
      const targetLang = btn.getAttribute('data-set-lang');
      applyLang(targetLang, true);
    });
  });

  const themeBtn = document.getElementById('theme-toggle');
  if (themeBtn) {
    themeBtn.addEventListener('click', () => {
      const current = document.documentElement.getAttribute('data-theme');
      applyTheme(current === 'dark' ? 'light' : 'dark', true);
    });
  }
}

async function copyText(text) {
  if (navigator.clipboard && navigator.clipboard.writeText) {
    await navigator.clipboard.writeText(text);
    return;
  }
  const textarea = document.createElement('textarea');
  textarea.value = text;
  textarea.style.position = 'fixed';
  textarea.style.opacity = '0';
  document.body.appendChild(textarea);
  textarea.select();
  document.execCommand('copy');
  document.body.removeChild(textarea);
}

function bindCopyButton(btn, getText) {
  const lang = document.documentElement.getAttribute('data-lang') || 'en';
  btn.textContent = copyLabel(lang, 'idle');

  btn.addEventListener('click', async () => {
    const currentLang =
      document.documentElement.getAttribute('data-lang') || 'en';
    try {
      await copyText(getText());
      btn.classList.add('copied');
      btn.textContent = copyLabel(currentLang, 'copied');
      setTimeout(() => {
        const latestLang =
          document.documentElement.getAttribute('data-lang') || 'en';
        btn.classList.remove('copied');
        btn.textContent = copyLabel(latestLang, 'idle');
      }, 1600);
    } catch (_) {
      btn.textContent = copyLabel(currentLang, 'failed');
    }
  });
}

function setupQuickCommandBox() {
  const box = document.getElementById('quick-cmd-box');
  if (!box) return;

  const tabs = Array.from(box.querySelectorAll('.quick-cmd-tab'));
  const cmdText = document.getElementById('quick-cmd-text');
  const noteEn = document.getElementById('quick-cmd-note-en');
  const noteZh = document.getElementById('quick-cmd-note-zh');
  const copyBtn = document.getElementById('quick-cmd-copy');

  function activateTab(tab) {
    tabs.forEach((t) => {
      const selected = t === tab;
      t.classList.toggle('active', selected);
      t.setAttribute('aria-selected', String(selected));
    });
    if (cmdText) {
      cmdText.textContent = tab.getAttribute('data-cmd') || '';
    }
    if (noteEn) {
      noteEn.textContent = tab.getAttribute('data-note-en') || '';
    }
    if (noteZh) {
      noteZh.textContent = tab.getAttribute('data-note-zh') || '';
    }
  }

  tabs.forEach((tab) => {
    tab.addEventListener('click', () => activateTab(tab));
  });

  if (copyBtn && cmdText) {
    bindCopyButton(copyBtn, () => cmdText.textContent || '');
  }
}

function setupCodeBlocks() {
  document.querySelectorAll('.code-block').forEach((block) => {
    const codeEl = block.querySelector('pre code');
    const copyBtn = block.querySelector('.copy-btn');
    if (!codeEl || !copyBtn) return;
    bindCopyButton(copyBtn, () => codeEl.textContent || '');
  });
}

function setupDocsNavigation() {
  const sidebar = document.getElementById('docs-sidebar');
  const backdrop = document.getElementById('sidebar-backdrop');
  const menuBtn = document.getElementById('mobile-menu-btn');
  const sidebarLinks = Array.from(document.querySelectorAll('.sidebar-link'));
  const sections = Array.from(document.querySelectorAll('.doc-section'));

  if (!sidebar || sections.length === 0) return;

  function closeSidebar() {
    sidebar.classList.remove('open');
    if (backdrop) backdrop.classList.remove('open');
    if (menuBtn) menuBtn.setAttribute('aria-expanded', 'false');
  }

  function openSidebar() {
    sidebar.classList.add('open');
    if (backdrop) backdrop.classList.add('open');
    if (menuBtn) menuBtn.setAttribute('aria-expanded', 'true');
  }

  if (menuBtn) {
    menuBtn.addEventListener('click', () => {
      if (sidebar.classList.contains('open')) {
        closeSidebar();
      } else {
        openSidebar();
      }
    });
  }

  if (backdrop) {
    backdrop.addEventListener('click', closeSidebar);
  }

  document.addEventListener('keydown', (e) => {
    if (e.key === 'Escape' && sidebar.classList.contains('open')) {
      closeSidebar();
    }
    if (
      e.key === '/' &&
      !e.ctrlKey &&
      !e.metaKey &&
      !e.altKey &&
      searchInput &&
      document.activeElement !== searchInput &&
      !['INPUT', 'TEXTAREA', 'SELECT'].includes(
        (document.activeElement && document.activeElement.tagName) || ''
      )
    ) {
      e.preventDefault();
      searchInput.focus();
    }
  });

  function setActiveLink(sectionId) {
    sidebarLinks.forEach((link) => {
      const matches = link.getAttribute('href') === `#${sectionId}`;
      link.classList.toggle('active', matches);
      if (matches) {
        link.setAttribute('aria-current', 'location');
      } else {
        link.removeAttribute('aria-current');
      }
    });
  }

  sidebarLinks.forEach((link) => {
    link.addEventListener('click', () => {
      const targetId = (link.getAttribute('href') || '').replace(/^#/, '');
      if (targetId) {
        setActiveLink(targetId);
      }
      closeSidebar();
    });
  });

  // Scrollspy with IntersectionObserver
  if ('IntersectionObserver' in window) {
    const observer = new IntersectionObserver(
      (entries) => {
        const visible = entries
          .filter((entry) => entry.isIntersecting)
          .sort((a, b) => a.boundingClientRect.top - b.boundingClientRect.top);
        if (visible.length > 0) {
          setActiveLink(visible[0].target.id);
        }
      },
      {
        rootMargin: '-84px 0px -65% 0px',
        threshold: 0,
      }
    );

    sections.forEach((sec) => observer.observe(sec));
  }

  // Sync initial hash
  const initialHash = window.location.hash.replace(/^#/, '');
  if (initialHash && document.getElementById(initialHash)) {
    setActiveLink(initialHash);
  } else if (sections[0]) {
    setActiveLink(sections[0].id);
  }

  // Search / Filter
  const searchInput = document.getElementById('docs-search-input');
  const clearBtn = document.getElementById('docs-search-clear');
  const statusEl = document.getElementById('search-status');
  const statusTextEl = document.getElementById('search-status-text');
  const statusResetBtn = document.getElementById('search-status-reset');

  function runSearch(rawQuery) {
    const query = rawQuery.trim().toLowerCase();
    const lang = document.documentElement.getAttribute('data-lang') || 'en';

    if (clearBtn) {
      clearBtn.classList.toggle('visible', query.length > 0);
    }

    if (!query) {
      sections.forEach((sec) => sec.classList.remove('hidden-by-search'));
      sidebarLinks.forEach((link) => link.classList.remove('hidden-by-search'));
      if (statusEl) {
        statusEl.classList.remove('visible', 'is-empty');
      }
      return;
    }

    let matchCount = 0;
    sections.forEach((sec) => {
      const clone = sec.cloneNode(true);
      clone
        .querySelectorAll(lang === 'zh' ? '.lang-en' : '.lang-zh')
        .forEach((el) => el.remove());
      const haystack = (clone.textContent || '').toLowerCase();
      const matched = haystack.includes(query);
      sec.classList.toggle('hidden-by-search', !matched);

      const navLink = sidebarLinks.find(
        (l) => l.getAttribute('href') === `#${sec.id}`
      );
      if (navLink) {
        navLink.classList.toggle('hidden-by-search', !matched);
      }
      if (matched) matchCount += 1;
    });

    if (statusEl && statusTextEl) {
      statusEl.classList.add('visible');
      statusEl.classList.toggle('is-empty', matchCount === 0);
      if (matchCount === 0) {
        statusTextEl.textContent =
          lang === 'zh'
            ? `未找到包含 “${rawQuery.trim()}” 的文档章节。`
            : `No guide sections matched "${rawQuery.trim()}".`;
      } else {
        statusTextEl.textContent =
          lang === 'zh'
            ? `找到 ${matchCount} 个匹配章节（关键词：“${rawQuery.trim()}”）`
            : `Showing ${matchCount} matching section${matchCount === 1 ? '' : 's'} for "${rawQuery.trim()}"`;
      }
    }
  }

  if (searchInput) {
    searchInput.addEventListener('input', (e) => {
      runSearch(e.target.value);
    });
    document.addEventListener('alice:langchange', () => {
      if (searchInput.value.trim()) {
        runSearch(searchInput.value);
      }
    });
  }

  function resetSearch() {
    if (searchInput) {
      searchInput.value = '';
      searchInput.focus();
    }
    runSearch('');
  }

  if (clearBtn) clearBtn.addEventListener('click', resetSearch);
  if (statusResetBtn) statusResetBtn.addEventListener('click', resetSearch);
}

function setupDemos() {
  const player = document.getElementById('demo-player');
  if (!player) return;
  const choices = [...document.querySelectorAll('.demo-list button')];
  if (choices.length === 0) return;

  const playVeil = document.getElementById('demo-play-btn');
  const stepBadge = document.getElementById('demo-step-badge');
  const captionEn = document.getElementById('demo-caption-en');
  const captionZh = document.getElementById('demo-caption-zh');
  const prevBtn = document.getElementById('demo-prev-btn');
  const nextBtn = document.getElementById('demo-next-btn');

  let activeIndex = 0;

  function syncPlayVeil() {
    if (!playVeil) return;
    const isPlaying = !player.paused && !player.ended;
    playVeil.classList.toggle('is-hidden', isPlaying);
  }

  function updateUrl(choiceId) {
    if (window.location.protocol === 'file:') return;
    try {
      const link = new URL(location.href);
      link.searchParams.set('demo', choiceId);
      link.searchParams.set('lang', document.documentElement.dataset.lang || 'en');
      link.hash = 'demos';
      history.replaceState(null, '', link);
    } catch (_) {
      // Ignore history errors in restricted contexts
    }
  }

  function select(choice, autoPlay = false) {
    activeIndex = Math.max(0, choices.indexOf(choice));
    for (const button of choices) {
      button.setAttribute('aria-pressed', String(button === choice));
    }
    player.setAttribute('aria-labelledby', choice.id);
    player.poster = `./assets/demos/${choice.id}.jpg`;
    player.src = `./assets/demos/${choice.id}.mp4`;

    if (stepBadge) {
      stepBadge.textContent = choice.getAttribute('data-step') || `0${activeIndex + 1} / 0${choices.length}`;
    }
    if (captionEn) {
      captionEn.textContent = choice.getAttribute('data-caption-en') || '';
    }
    if (captionZh) {
      captionZh.textContent = choice.getAttribute('data-caption-zh') || '';
    }

    if (autoPlay) {
      player.play().catch(() => {});
    } else {
      syncPlayVeil();
    }
  }

  const url = new URL(location.href);
  const initial = choices.find((button) => button.id === url.searchParams.get('demo')) || choices[0];
  select(initial, false);

  for (const button of choices) {
    button.addEventListener('click', () => {
      if (button.getAttribute('aria-pressed') !== 'true') {
        select(button, true);
      } else {
        player.play().catch(() => {});
      }
      updateUrl(button.id);
    });
  }

  if (playVeil) {
    playVeil.addEventListener('click', () => {
      player.play().catch(() => {});
    });
  }

  if (prevBtn) {
    prevBtn.addEventListener('click', () => {
      const target = choices[(activeIndex - 1 + choices.length) % choices.length];
      select(target, true);
      updateUrl(target.id);
    });
  }

  if (nextBtn) {
    nextBtn.addEventListener('click', () => {
      const target = choices[(activeIndex + 1) % choices.length];
      select(target, true);
      updateUrl(target.id);
    });
  }

  player.addEventListener('play', syncPlayVeil);
  player.addEventListener('playing', syncPlayVeil);
  player.addEventListener('pause', syncPlayVeil);
  player.addEventListener('ended', syncPlayVeil);
}

// Initialize on DOM ready
function init() {
  applyTheme(detectInitialTheme(), false);
  applyLang(detectInitialLang(), false);
  setupControls();
  setupDemos();
  setupQuickCommandBox();
  setupCodeBlocks();
  setupDocsNavigation();
}

if (document.readyState === 'loading') {
  document.addEventListener('DOMContentLoaded', init);
} else {
  init();
}
})();
