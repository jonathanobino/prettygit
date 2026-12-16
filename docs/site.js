const theme = document.querySelector('#theme');
theme.hidden = false;
theme.onclick = () => {
  const dark = document.body.classList.toggle('dark');
  theme.setAttribute('aria-pressed', dark);
};

const views = {
  log: ['PrettyGit log grouped by day, with the query parser refactor selected',
    'Browse commits by day. Press Enter to inspect a commit.'],
  status: ['Staged, unstaged and untracked files on the trail search branch',
    'Open a staged or unstaged file to review its changes.'],
  diff: ['Side-by-side TypeScript diff showing changes to search terms and result limits',
    'Press s to switch between unified and side-by-side diffs.']
};

const preview = document.querySelector('#preview');
const caption = document.querySelector('figcaption');
document.querySelector('.switch').hidden = false;
const buttons = document.querySelectorAll('[data-view]');
for (const button of buttons) {
  button.onclick = () => {
    const view = button.dataset.view;
    for (const item of buttons) item.setAttribute('aria-pressed', item === button);
    preview.src = document.querySelector('#zoom').href = `screenshots/${view}-dark.png`;
    preview.alt = views[view][0];
    caption.replaceChildren(caption.querySelector('code'), views[view][1]);
    caption.firstElementChild.textContent = `prettygit ${view}`;
  };
}

const copy = document.querySelector('#copy');
if (navigator.clipboard) {
  copy.hidden = false;
  let reset;
  copy.onclick = async () => {
    try {
      await navigator.clipboard.writeText(document.querySelector('pre').textContent);
      copy.textContent = 'Copied!';
    } catch {
      copy.textContent = 'Select and copy manually';
    }
    clearTimeout(reset);
    reset = setTimeout(() => { copy.textContent = 'Copy'; }, 2500);
  };
}
