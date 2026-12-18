# The exs package repository server (tools/pkgserver.py) as a Docker image.
#
#   docker build -t exs-pkgserver .                       (or: make docker)
#   docker run -d -p 8080:8080 -v exs-repo:/repo exs-pkgserver
#
# The bundled packages (packages/*) are built in the first stage and put into
# the image. On start they are copied into /repo (a volume) where they are
# missing, so packages published there survive restarts and image updates.
# Uploads are allowed when EXS_PKG_TOKEN is set:
#   docker run -d -p 8080:8080 -v exs-repo:/repo -e EXS_PKG_TOKEN=secret exs-pkgserver
#   curl -T mytool-1.0.pkg -H "Authorization: Bearer secret" http://localhost:8080/
#
# --build-arg WITH_JAVA=0 leaves the java package out (no JDK needed).

FROM debian:trixie-slim AS build
ARG WITH_JAVA=1
RUN apt-get update \
 && apt-get install -y --no-install-recommends clang lld llvm make python3 \
      $(if [ "$WITH_JAVA" = 1 ]; then echo openjdk-21-jdk-headless; fi) \
 && rm -rf /var/lib/apt/lists/*
WORKDIR /src
COPY . .
RUN make -j"$(nproc)" server-repo BUILD=/build SERVE_REPO=/seed \
 && ls -l /seed

FROM python:3.13-alpine
RUN adduser -D -H -u 1000 exs \
 && mkdir -p /repo && chown exs:exs /repo
COPY tools/pkgserver.py tools/mkrepo.py /app/
COPY tools/docker/entrypoint.sh /app/entrypoint.sh
COPY --from=build /seed /seed
USER exs
VOLUME /repo
EXPOSE 8080
ENV EXS_PKG_SEED=1
HEALTHCHECK --interval=30s --timeout=5s --start-period=5s \
  CMD python3 -c "import urllib.request; urllib.request.urlopen('http://127.0.0.1:8080/INDEX', timeout=4)"
ENTRYPOINT ["/app/entrypoint.sh"]
