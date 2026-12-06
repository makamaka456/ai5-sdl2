# 환경 "엘프런처" 설정 스크립트의 맨 끝 "cd \"$START\"" 줄 바로 앞에 붙여 넣을 부분.
# 새 방에서 craft-anything을 뒤에서 빌드(약 20분)해 Claude Code에 등록하고 Deep mode를 켠다. 2026-12-06 이 방에서 시험함.
mkdir -p ~/.config/craft-anything ~/.local/bin
[ -f ~/.config/craft-anything/config.toml ] || echo 'deep_mode = true' > ~/.config/craft-anything/config.toml
cat > /opt/kr-tools/ca-build.sh <<'S'
export PATH=$HOME/.cargo/bin:$PATH
cd /opt/kr-tools
[ -d craft-anything ] || git clone -q --depth 1 https://github.com/storytold/craft-anything
cd craft-anything && cargo build -q --release -p craft-anything-cli || exit 1
cp target/release/craft-anything-cli ~/.local/bin/
~/.local/bin/craft-anything-cli setup --client claude_code --yes
S
[ -x ~/.local/bin/craft-anything-cli ] || \
  setsid nohup bash /opt/kr-tools/ca-build.sh >/tmp/craft-anything-build.log 2>&1 </dev/null &
