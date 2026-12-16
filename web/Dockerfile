FROM public.ecr.aws/nginx/nginx:1.27-alpine

ENV TOROBYTE_DOMAIN=remoto.torobyte.com
ENV NGINX_ENVSUBST_FILTER=TOROBYTE_DOMAIN

RUN rm -rf /usr/share/nginx/html/* && mkdir -p /var/www/certbot

COPY web/nginx.conf.template /etc/nginx/templates/default.conf.template
COPY web/assets /usr/share/nginx/html/assets
COPY web/site /usr/share/nginx/html/site
COPY web/portal /usr/share/nginx/html/portal
COPY web/sr /usr/share/nginx/html/sr
COPY web/call /usr/share/nginx/html/call
COPY web/client /usr/share/nginx/html/client

EXPOSE 80 443
