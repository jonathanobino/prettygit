if (navigator.clipboard) {
  for (const shell of document.querySelectorAll('.shell')) {
    const copy = shell.querySelector('.copy');
    if (!copy) continue;
    copy.hidden = false;
    let reset;
    copy.onclick = async () => {
      try {
        await navigator.clipboard.writeText(shell.querySelector('pre').textContent);
        copy.textContent = 'Copied!';
      } catch {
        copy.textContent = 'Select and copy manually';
      }
      clearTimeout(reset);
      reset = setTimeout(() => { copy.textContent = 'Copy command'; }, 2500);
    };
  }
}

const system = matchMedia('(prefers-color-scheme: dark)');
const modes = document.querySelectorAll('#theme button');
const views = document.querySelectorAll('.gallery button');
const screenshot = document.querySelector('#original img');
const descriptions = {
  log: screenshot ? screenshot.alt : '',
  status: 'PrettyGit status with staged, unstaged and untracked files in Ghostty',
  diff: 'PrettyGit unified diff of TypeScript search code in Ghostty',
  show: 'PrettyGit commit inspector with the query parser refactor open in Ghostty'
};
let mode = 'system';
let view = 'log';
try {
  mode = localStorage.getItem('prettygit-theme') || mode;
} catch { /* Storage is optional. */ }

function imagePath(name) {
  return `screenshots/${name}${document.body.classList.contains('light') ? '' : '-dark'}.png`;
}

function showScreenshot() {
  const path = imagePath(view);
  screenshot.src = path;
  screenshot.alt = descriptions[view];
  document.querySelector('#original').href = path;
  document.querySelector('#full').href = path;
  document.querySelector('figcaption span').textContent = `prettygit ${view}`;
  for (const button of views) button.setAttribute('aria-pressed', button.dataset.view === view);
}

function applyTheme() {
  const light = mode === 'light' || (mode === 'system' && !system.matches);
  document.body.classList.toggle('light', light);
  for (const button of modes) button.setAttribute('aria-pressed', button.dataset.theme === mode);
  for (const link of document.querySelectorAll('[data-image]')) link.href = imagePath(link.dataset.image);
  if (screenshot) showScreenshot();
}

for (const button of modes) {
  button.onclick = () => {
    mode = button.dataset.theme;
    applyTheme();
    try {
      localStorage.setItem('prettygit-theme', mode);
    } catch { /* Keep the choice for this page. */ }
  };
}
for (const button of views) {
  button.onclick = () => {
    view = button.dataset.view;
    document.querySelector('figure').classList.add('switched');
    showScreenshot();
  };
}
system.addEventListener('change', () => {
  if (mode === 'system') applyTheme();
});
applyTheme();
document.querySelector('#theme').hidden = false;
if (screenshot) {
  document.querySelector('.gallery').hidden = false;


  const viewer = document.querySelector('dialog');
  const viewport = viewer.querySelector('.viewport');
  const enlarged = viewer.querySelector('img');
  const scale = viewer.querySelector('#scale');

  function setScale(actual) {
    viewport.classList.toggle('actual', actual);
    scale.textContent = actual ? 'Fit' : 'Actual size';
    viewport.scrollTo(0, 0);
  }

  const names = Array.from(views, button => button.dataset.view);
  let current;

  function displayImage(name) {
    current = names.indexOf(name);
    enlarged.src = imagePath(name);
    enlarged.alt = descriptions[name];
    viewer.querySelector('code').textContent = `prettygit ${name}`;
    setScale(false);
  }

  function step(offset) {
    displayImage(names[(current + offset + names.length) % names.length]);
  }

  if (viewer.showModal) {
    for (const link of document.querySelectorAll('#original, #full, [data-image]')) {
      link.setAttribute('aria-haspopup', 'dialog');
      link.onclick = event => {
        if (event.ctrlKey || event.metaKey || event.shiftKey || event.altKey) return;
        event.preventDefault();
        displayImage(link.dataset.image || view);
        viewer.showModal();
      };
    }
  }
  viewer.querySelector('#previous').onclick = () => step(-1);
  viewer.querySelector('#next').onclick = () => step(1);
  viewer.onkeydown = event => {
    if (viewport.classList.contains('actual') || event.altKey || event.metaKey || event.ctrlKey) return;
    if (event.key !== 'ArrowLeft' && event.key !== 'ArrowRight') return;
    event.preventDefault();
    step(event.key === 'ArrowLeft' ? -1 : 1);
  };
  scale.onclick = enlarged.onclick = () => setScale(!viewport.classList.contains('actual'));
  viewer.querySelector('#close').onclick = () => viewer.close();
  viewer.onclick = event => {
    if (event.target === viewer) viewer.close();
  };

  if ('IntersectionObserver' in window) {
    const graph = new IntersectionObserver(([entry]) => {
      if (!entry.isIntersecting) return;
      entry.target.classList.add('drawing');
      graph.disconnect();
    });
    graph.observe(document.querySelector('.workflow'));
  }

  const keys = document.querySelectorAll('.guide kbd');
  document.addEventListener('keydown', event => {
    if (viewer.open || event.repeat || event.ctrlKey || event.metaKey || event.altKey) return;
    const name = event.key === 'Escape' ? 'Esc' : event.key;
    for (const key of keys) {
      if (key.textContent !== name) continue;
      key.classList.add('pressed');
      setTimeout(() => key.classList.remove('pressed'), 220);
    }
  });
}
