# CoPoster project instructions

## Branch and pull request workflow

1. Before editing, verify the repository root, the `origin` remote, the active branch, and any existing local changes. Preserve work already in progress. For each new change, fetch `origin/main` and create a dedicated branch from its latest commit.
2. Make and commit the change on the dedicated branch. Run the relevant checks before opening a pull request. Build and test changes to the Windows-native C++ application through their normal entry points. For documentation-only changes, review the rendered Markdown and run `git diff --check`.
3. Push the dedicated branch and open a pull request targeting `main`. Use an English title and description. Summarize the changes, the checks you ran, and anything you could not verify. Confirm that `coposter/owner-review` passes and leave the pull request open for the repository owner.
4. The repository owner, `StoneTang1981`, merges pull requests manually. Agents must not push directly to `main`, merge pull requests, or enable automatic merging.

External contributors submit pull requests from forks. The repository owner must approve the latest commit before merging an external pull request. A new commit requires a fresh approval.
