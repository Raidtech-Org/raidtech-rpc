# raidtech-rpc — prototype (étape 1)
# Le SDK Discord (non redistribuable) vient du dossier local sdk/linux/, extrait du zip officiel.

# Miroir AWS des images officielles Docker : évite la limite de pulls anonymes de Docker Hub (429)
FROM public.ecr.aws/docker/library/debian:bookworm-slim AS build
RUN apt-get update \
 && apt-get install -y --no-install-recommends g++ libssl-dev ca-certificates curl libstb-dev \
      libasound2 libpulse0 libx11-6 \
 && rm -rf /var/lib/apt/lists/*
WORKDIR /src
ARG HTTPLIB_VERSION=v0.18.1
ARG JSON_VERSION=v3.11.3
RUN curl -fsSL -o httplib.h "https://raw.githubusercontent.com/yhirose/cpp-httplib/${HTTPLIB_VERSION}/httplib.h" \
 && curl -fsSL -o json.hpp "https://github.com/nlohmann/json/releases/download/${JSON_VERSION}/json.hpp"
# Le SDK n'est pas dans le dépôt : il arrive par le contexte additionnel "sdk"
# (compose : additional_contexts.sdk ; en ligne de commande : --build-context sdk=sdk/linux)
COPY --from=sdk include/ sdk/include/
COPY --from=sdk lib/libdiscord_partner_sdk.so sdk/lib/
COPY src/main.cpp .
RUN g++ -std=c++17 -O2 -I. -Isdk/include main.cpp -o raidtech-rpc \
      -Lsdk/lib -ldiscord_partner_sdk -lssl -lcrypto -pthread -Wl,-rpath,/app/lib

FROM public.ecr.aws/docker/library/debian:bookworm-slim
RUN apt-get update \
 && apt-get install -y --no-install-recommends libssl3 ca-certificates \
      libasound2 libpulse0 libx11-6 libatomic1 \
 && rm -rf /var/lib/apt/lists/* \
 && useradd -r -u 10001 -d /data rpc \
 && mkdir -p /data && chown rpc /data
COPY --from=build /src/raidtech-rpc /app/raidtech-rpc
COPY --from=build /src/sdk/lib/libdiscord_partner_sdk.so /app/lib/
# Échoue au build si une dépendance de la lib Discord manque dans l'image
RUN ! ldd /app/lib/libdiscord_partner_sdk.so /app/raidtech-rpc | grep "not found"
USER rpc
VOLUME /data
EXPOSE 8787
HEALTHCHECK --interval=30s --timeout=5s CMD ["/bin/bash", "-c","exec 3<>/dev/tcp/127.0.0.1/8787 || exit 1"]
ENTRYPOINT ["/app/raidtech-rpc"]
