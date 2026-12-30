data "aws_caller_identity" "current" {}
data "aws_partition" "current" {}

locals {
  public_origin = var.public_origin != "" ? trimsuffix(var.public_origin, "/") : format(
    "%s://%s",
    var.certificate_arn == "" ? "http" : "https",
    aws_lb.arrakis.dns_name
  )
  backend_repository_arn  = aws_ecr_repository.backend.arn
  frontend_repository_arn = aws_ecr_repository.frontend.arn
  account_registry        = "${data.aws_caller_identity.current.account_id}.dkr.ecr.${var.aws_region}.${data.aws_partition.current.dns_suffix}"
  log_group_name          = "/arrakis/${var.environment}/compose"
}

resource "terraform_data" "origin_validation" {
  input = local.public_origin

  lifecycle {
    precondition {
      condition = (
        var.certificate_arn == ""
        ? (var.public_origin == "" || startswith(var.public_origin, "http://"))
        : (var.public_origin != "" && startswith(var.public_origin, "https://"))
      )
      error_message = "Set public_origin to the exact http:// or https:// origin; HTTPS requires an https origin covered by the ACM certificate."
    }
  }
}

resource "aws_vpc" "arrakis" {
  cidr_block           = var.vpc_cidr
  enable_dns_support   = true
  enable_dns_hostnames = true
  tags                 = { Name = "arrakis-${var.environment}" }
}

resource "aws_internet_gateway" "arrakis" {
  vpc_id = aws_vpc.arrakis.id
  tags   = { Name = "arrakis-${var.environment}" }
}

resource "aws_subnet" "public" {
  for_each = {
    for index, zone_id in var.availability_zone_ids : zone_id => index
  }

  vpc_id                  = aws_vpc.arrakis.id
  availability_zone_id    = each.key
  cidr_block              = cidrsubnet(var.vpc_cidr, 8, each.value + 10)
  map_public_ip_on_launch = true
  tags                    = { Name = "arrakis-${var.environment}-${each.key}" }
}

resource "aws_route_table" "public" {
  vpc_id = aws_vpc.arrakis.id
  tags   = { Name = "arrakis-${var.environment}-public" }
}

resource "aws_route" "internet" {
  route_table_id         = aws_route_table.public.id
  destination_cidr_block = "0.0.0.0/0"
  gateway_id             = aws_internet_gateway.arrakis.id
}

resource "aws_route_table_association" "public" {
  for_each       = aws_subnet.public
  subnet_id      = each.value.id
  route_table_id = aws_route_table.public.id
}

resource "aws_security_group" "load_balancer" {
  name        = "arrakis-${var.environment}-alb"
  description = "Public HTTP(S) entry point for the Arrakis research UI."
  vpc_id      = aws_vpc.arrakis.id

  ingress {
    description = "HTTP"
    from_port   = 80
    to_port     = 80
    protocol    = "tcp"
    cidr_blocks = ["0.0.0.0/0"]
  }

  dynamic "ingress" {
    for_each = var.certificate_arn == "" ? [] : [443]
    content {
      description = "HTTPS"
      from_port   = ingress.value
      to_port     = ingress.value
      protocol    = "tcp"
      cidr_blocks = ["0.0.0.0/0"]
    }
  }

  egress {
    from_port   = 0
    to_port     = 0
    protocol    = "-1"
    cidr_blocks = ["0.0.0.0/0"]
  }
}

resource "aws_security_group" "host" {
  name        = "arrakis-${var.environment}-host"
  description = "Compose host; only the ALB can reach the frontend port."
  vpc_id      = aws_vpc.arrakis.id

  ingress {
    description     = "Frontend from ALB"
    from_port       = 3000
    to_port         = 3000
    protocol        = "tcp"
    security_groups = [aws_security_group.load_balancer.id]
  }

  egress {
    from_port   = 0
    to_port     = 0
    protocol    = "-1"
    cidr_blocks = ["0.0.0.0/0"]
  }
}

resource "aws_lb" "arrakis" {
  name               = "arrakis-${var.environment}"
  internal           = false
  load_balancer_type = "application"
  security_groups    = [aws_security_group.load_balancer.id]
  subnets            = [for subnet in values(aws_subnet.public) : subnet.id]

  enable_deletion_protection = false
}

resource "aws_lb_target_group" "frontend" {
  name        = "arrakis-${var.environment}-ui"
  port        = 3000
  protocol    = "HTTP"
  target_type = "instance"
  vpc_id      = aws_vpc.arrakis.id

  health_check {
    enabled             = true
    path                = "/"
    matcher             = "200-399"
    interval            = 30
    timeout             = 5
    healthy_threshold   = 2
    unhealthy_threshold = 3
  }
}

resource "aws_lb_listener" "http" {
  load_balancer_arn = aws_lb.arrakis.arn
  port              = 80
  protocol          = "HTTP"

  default_action {
    type             = var.certificate_arn == "" ? "forward" : "redirect"
    target_group_arn = var.certificate_arn == "" ? aws_lb_target_group.frontend.arn : null

    dynamic "redirect" {
      for_each = var.certificate_arn == "" ? [] : [1]
      content {
        port        = "443"
        protocol    = "HTTPS"
        status_code = "HTTP_301"
      }
    }
  }
}

resource "aws_lb_listener" "https" {
  count             = var.certificate_arn == "" ? 0 : 1
  load_balancer_arn = aws_lb.arrakis.arn
  port              = 443
  protocol          = "HTTPS"
  certificate_arn   = var.certificate_arn
  ssl_policy        = "ELBSecurityPolicy-TLS13-1-2-2021-06"

  default_action {
    type             = "forward"
    target_group_arn = aws_lb_target_group.frontend.arn
  }
}

resource "aws_ecr_repository" "backend" {
  name                 = var.backend_repository_name
  image_tag_mutability = "IMMUTABLE"
  image_scanning_configuration { scan_on_push = true }
  encryption_configuration { encryption_type = "AES256" }
}

resource "aws_ecr_repository" "frontend" {
  name                 = var.frontend_repository_name
  image_tag_mutability = "IMMUTABLE"
  image_scanning_configuration { scan_on_push = true }
  encryption_configuration { encryption_type = "AES256" }
}

resource "aws_ecr_lifecycle_policy" "backend" {
  repository = aws_ecr_repository.backend.name
  policy = jsonencode({
    rules = [{
      rulePriority = 1
      description  = "Retain the ten newest immutable release images."
      selection    = { tagStatus = "any", countType = "imageCountMoreThan", countNumber = 10 }
      action       = { type = "expire" }
    }]
  })
}

resource "aws_ecr_lifecycle_policy" "frontend" {
  repository = aws_ecr_repository.frontend.name
  policy = jsonencode({
    rules = [{
      rulePriority = 1
      description  = "Retain the ten newest immutable release images."
      selection    = { tagStatus = "any", countType = "imageCountMoreThan", countNumber = 10 }
      action       = { type = "expire" }
    }]
  })
}

resource "aws_secretsmanager_secret" "runtime" {
  name                    = var.secret_name
  recovery_window_in_days = 7
}

resource "aws_iam_role" "host" {
  name = "arrakis-${var.environment}-host"
  assume_role_policy = jsonencode({
    Version = "2012-10-17"
    Statement = [{
      Effect    = "Allow"
      Action    = "sts:AssumeRole"
      Principal = { Service = "ec2.amazonaws.com" }
    }]
  })
}

resource "aws_iam_role_policy_attachment" "host_ssm" {
  role       = aws_iam_role.host.name
  policy_arn = "arn:${data.aws_partition.current.partition}:iam::aws:policy/AmazonSSMManagedInstanceCore"
}

resource "aws_iam_role_policy" "host_runtime" {
  name = "arrakis-runtime-access"
  role = aws_iam_role.host.id
  policy = jsonencode({
    Version = "2012-10-17"
    Statement = [
      {
        Sid      = "PullArrakisImages"
        Effect   = "Allow"
        Action   = ["ecr:GetAuthorizationToken"]
        Resource = "*"
      },
      {
        Sid      = "PullRepositoryLayers"
        Effect   = "Allow"
        Action   = ["ecr:BatchCheckLayerAvailability", "ecr:BatchGetImage", "ecr:GetDownloadUrlForLayer"]
        Resource = [local.backend_repository_arn, local.frontend_repository_arn]
      },
      {
        Sid      = "ReadRuntimeSecret"
        Effect   = "Allow"
        Action   = ["secretsmanager:GetSecretValue"]
        Resource = aws_secretsmanager_secret.runtime.arn
      },
      {
        Sid      = "WriteComposeLogs"
        Effect   = "Allow"
        Action   = ["logs:CreateLogStream", "logs:DescribeLogStreams", "logs:PutLogEvents"]
        Resource = "${aws_cloudwatch_log_group.compose.arn}:*"
      }
    ]
  })
}

resource "aws_iam_instance_profile" "host" {
  name = "arrakis-${var.environment}-host"
  role = aws_iam_role.host.name
}

resource "aws_instance" "host" {
  ami                         = var.ubuntu_ami_id
  instance_type               = var.instance_type
  subnet_id                   = values(aws_subnet.public)[0].id
  vpc_security_group_ids      = [aws_security_group.host.id]
  iam_instance_profile        = aws_iam_instance_profile.host.name
  associate_public_ip_address = true
  monitoring                  = true

  metadata_options {
    http_endpoint = "enabled"
    http_tokens   = "required"
  }

  root_block_device {
    encrypted             = true
    volume_type           = "gp3"
    volume_size           = var.root_volume_size_gib
    delete_on_termination = false
  }

  user_data = templatefile("${path.module}/user_data.sh.tftpl", {
    deploy_script_base64 = filebase64("${path.module}/scripts/arrakis-deploy.sh")
    aws_region           = var.aws_region
    account_id           = data.aws_caller_identity.current.account_id
    backend_repo         = aws_ecr_repository.backend.name
    frontend_repo        = aws_ecr_repository.frontend.name
    runtime_secret_arn   = aws_secretsmanager_secret.runtime.arn
    public_origin        = local.public_origin
    log_group_name       = local.log_group_name
    github_repository    = var.github_repository
    github_branch        = var.github_branch
  })

  user_data_replace_on_change = false
  tags                        = { Name = "arrakis-${var.environment}-compose" }
}

resource "aws_lb_target_group_attachment" "host" {
  target_group_arn = aws_lb_target_group.frontend.arn
  target_id        = aws_instance.host.id
  port             = 3000
}

resource "aws_cloudwatch_metric_alarm" "instance_status" {
  alarm_name          = "arrakis-${var.environment}-ec2-status-check"
  alarm_description   = "The Arrakis Compose host failed an EC2 status check."
  namespace           = "AWS/EC2"
  metric_name         = "StatusCheckFailed_Instance"
  statistic           = "Maximum"
  period              = 60
  evaluation_periods  = 2
  threshold           = 1
  comparison_operator = "GreaterThanOrEqualToThreshold"
  dimensions          = { InstanceId = aws_instance.host.id }
  treat_missing_data  = "notBreaching"
}

resource "aws_cloudwatch_log_group" "compose" {
  name              = local.log_group_name
  retention_in_days = 30
}

resource "aws_iam_openid_connect_provider" "github" {
  url            = "https://token.actions.githubusercontent.com"
  client_id_list = ["sts.amazonaws.com"]
}

resource "aws_iam_role" "github_deploy" {
  name = "arrakis-${var.environment}-github-deploy"
  assume_role_policy = jsonencode({
    Version = "2012-10-17"
    Statement = [{
      Effect = "Allow"
      Action = "sts:AssumeRoleWithWebIdentity"
      Principal = {
        Federated = aws_iam_openid_connect_provider.github.arn
      }
      Condition = {
        StringEquals = {
          "token.actions.githubusercontent.com:aud" = "sts.amazonaws.com"
          "token.actions.githubusercontent.com:sub" = "repo:${var.github_repository}:ref:refs/heads/${var.github_branch}"
        }
      }
    }]
  })
}

resource "aws_iam_role_policy" "github_deploy" {
  name = "arrakis-ecr-publish-and-ssm-deploy"
  role = aws_iam_role.github_deploy.id
  policy = jsonencode({
    Version = "2012-10-17"
    Statement = [
      {
        Sid      = "AuthenticateToECR"
        Effect   = "Allow"
        Action   = ["ecr:GetAuthorizationToken"]
        Resource = "*"
      },
      {
        Sid    = "PublishImages"
        Effect = "Allow"
        Action = [
          "ecr:BatchCheckLayerAvailability", "ecr:CompleteLayerUpload", "ecr:InitiateLayerUpload",
          "ecr:PutImage", "ecr:UploadLayerPart", "ecr:DescribeImages"
        ]
        Resource = [local.backend_repository_arn, local.frontend_repository_arn]
      },
      {
        Sid      = "FindHost"
        Effect   = "Allow"
        Action   = ["ec2:DescribeInstances"]
        Resource = "*"
      },
      {
        Sid    = "RunDeploymentCommand"
        Effect = "Allow"
        Action = ["ssm:SendCommand"]
        Resource = [
          "arn:${data.aws_partition.current.partition}:ssm:${var.aws_region}::document/AWS-RunShellScript",
          aws_instance.host.arn
        ]
      },
      {
        Sid      = "WaitForDeploymentCommand"
        Effect   = "Allow"
        Action   = ["ssm:GetCommandInvocation", "ssm:ListCommandInvocations"]
        Resource = "*"
      }
    ]
  })
}
