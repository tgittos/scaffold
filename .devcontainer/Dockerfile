# Two flavors: ci (the build and test toolchain only, what CI pulls or
# builds) and dev (ci plus the interactive tools, the default target that
# `docker build -t scaffold-dev .devcontainer/` produces).
FROM debian:bookworm-slim AS ci

RUN apt-get update && apt-get install -y \
    curl \
    git \
    wget \
    unzip \
    autotools-dev \
    autoconf \
    automake \
    m4 \
    procps \
    libatomic1 \
    zip \
    jq \
    xxd \
    file \
    binutils \
    && rm -rf /var/lib/apt/lists/*

# CI mounts a checkout owned by the runner's uid; without this, git refuses it
# and the build version falls back to 0.0.0.
RUN git config --system --add safe.directory '*'

RUN touch ~/.bashrc && chmod +x ~/.bashrc

RUN curl -LsSf https://astral.sh/uv/install.sh | sh

RUN curl -fsSL -o cosmocc-4.0.2.zip \
        https://github.com/jart/cosmopolitan/releases/download/4.0.2/cosmocc-4.0.2.zip && \
    unzip cosmocc-4.0.2.zip -d /opt/cosmos && \
    rm cosmocc-4.0.2.zip

ENV PATH="/opt/cosmos/bin:/root/.local/bin:$PATH"

ENV CC="cosmocc -I/opt/cosmos/include -L/opt/cosmos/lib"
ENV CXX="cosmoc++ -I/opt/cosmos/include -L/opt/cosmos/lib"
ENV PKG_CONFIG="pkg-config --with-path=/opt/cosmos/lib/pkgconfig"
ENV INSTALL="cosmoinstall"
ENV AR="cosmoar"

# Copy and set up entrypoint for APE binfmt_misc registration
COPY entrypoint.sh /entrypoint.sh
RUN chmod +x /entrypoint.sh

ENTRYPOINT ["/entrypoint.sh"]
CMD ["bash"]

FROM ci AS dev

RUN apt-get update && apt-get install -y \
    valgrind \
    ripgrep \
    vim \
    gdb \
    && rm -rf /var/lib/apt/lists/*

RUN curl -o- https://raw.githubusercontent.com/nvm-sh/nvm/v0.40.3/install.sh | bash
RUN . ~/.nvm/nvm.sh && . ~/.bashrc && nvm install node && npm i -g @anthropic-ai/claude-code
ENV CLAUDE_CODE_EXPERIMENTAL_AGENT_TEAMS=1
