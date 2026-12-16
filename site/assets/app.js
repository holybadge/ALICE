// ALICE Documentation — Shared Client Logic (Vanilla ES Module)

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
    if (saved === 'light' || saved === 'dark') {
      return saved;
    }
  } catch (_) {
    // Ignore storage access restrictions
  }
  return window.matchMedia &&
    window.matchMedia('(prefers-color-scheme: dark)').matches
    ? 'dark'
    : 'light';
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
  const titleAttr =
    normalized === 'zh' ? 'data-title-zh' : 'data-title-en';
  const descAttr =
    normalized === 'zh' ? 'data-desc-zh' : 'data-desc-en';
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
  document.querySelectorAll('.copy-btn').forEach((btn) => {
    if (!btn.classList.contains('copied')) {
      btn.textContent = normalized === 'zh' ? '复制' : 'Copy';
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

function setupCodeBlocks() {
  const lang = document.documentElement.getAttribute('data-lang') || 'en';
  document.querySelectorAll('.code-block').forEach((block) => {
    const codeEl = block.querySelector('pre code');
    const copyBtn = block.querySelector('.copy-btn');
    if (!codeEl || !copyBtn) return;

    copyBtn.textContent = lang === 'zh' ? '复制' : 'Copy';
    copyBtn.addEventListener('click', async () => {
      const currentLang =
        document.documentElement.getAttribute('data-lang') || 'en';
      try {
        await copyText(codeEl.textContent || '');
        copyBtn.classList.add('copied');
        copyBtn.textContent = currentLang === 'zh' ? '已复制' : 'Copied';
        setTimeout(() => {
          const latestLang =
            document.documentElement.getAttribute('data-lang') || 'en';
          copyBtn.classList.remove('copied');
          copyBtn.textContent = latestLang === 'zh' ? '复制' : 'Copy';
        }, 1800);
      } catch (_) {
        copyBtn.textContent = currentLang === 'zh' ? '复制失败' : 'Failed';
      }
    });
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
        rootMargin: '-80px 0px -65% 0px',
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
      if (statusEl) statusEl.classList.remove('visible');
      return;
    }

    let matchCount = 0;
    sections.forEach((sec) => {
      // Search within the currently visible language text plus shared code/keywords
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

// Initialize on DOM ready
function init() {
  applyTheme(detectInitialTheme(), false);
  applyLang(detectInitialLang(), false);
  setupControls();
  setupCodeBlocks();
  setupDocsNavigation();
}

if (document.readyState === 'loading') {
  document.addEventListener('DOMContentLoaded', init);
} else {
  init();
}
